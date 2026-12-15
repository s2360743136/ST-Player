#include "vault.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QSettings>
#include <QSysInfo>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "app_settings.h"
#include "crypto/encoding.h"
#include "crypto/stpenc.h"
#include "crypto/vault_keys.h"

namespace mp::ui {

namespace {

using Kind = UnlockError::Kind;

const QString kTokenKey = QStringLiteral("vault/token");  // 登录令牌（DPAPI）
const QString kEmailKey = QStringLiteral("vault/email");
// 以下几项在每个账号自己的组里（见 Vault::account_group）
const QString kUserKeyName = QStringLiteral("userKey");    // 用户密钥（DPAPI）
const QString kKeyCheckName = QStringLiteral("keyCheck");  // 服务器上的密钥校验值（不是秘密，离线时显示状态用）
const QString kReceivedName = QStringLiteral("received");  // 领取的分享（DPAPI 的 JSON）：编号 → 分享密钥、文件、文件名…
const QString kCreatedName = QStringLiteral("created");    // 自己建的分享（DPAPI 的 JSON）：编号 → 链接、提取码
const QString kPathsName = QStringLiteral("paths");        // 文件编号 → 加密文件在这台电脑上的位置

QString b64(std::span<const std::uint8_t> data) {
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(data.data()), static_cast<qsizetype>(data.size())).toBase64());
}

std::optional<crypto::Bytes> from_b64(const QJsonValue& value) {
    if (!value.isString()) {
        return std::nullopt;
    }
    const auto decoded =
        QByteArray::fromBase64Encoding(value.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        return std::nullopt;
    }
    return crypto::Bytes(decoded.decoded.begin(), decoded.decoded.end());
}

// QString 和 std::string 之间都按 UTF-8 转（文件名、密钥写法都可能有中文）
std::string utf8(const QString& text) { return text.toStdString(); }
QString from_utf8(const std::string& text) { return QString::fromStdString(text); }

std::filesystem::path fs_path(const QString& path) {
#if defined(_WIN32)
    return {path.toStdWString()};
#else
    return {path.toStdString()};
#endif
}

// 异步请求的回调里要用到钥匙时捕获这个：所有回调都销毁以后自动清零，
// 不像按值捕获的拷贝那样，随回调对象一起释放却还留在内存里
using SharedKey = std::shared_ptr<const crypto::Key256>;

SharedKey make_wiping_key(const crypto::Key256& key) {
    return SharedKey(new crypto::Key256(key), [](const crypto::Key256* p) {
        crypto::wipe(*const_cast<crypto::Key256*>(p));
        delete p;
    });
}

// 装过密钥文字的字节数组、字符串用完抹掉
void wipe_text(QByteArray& text) {
    crypto::wipe(std::span(reinterpret_cast<std::uint8_t*>(text.data()), static_cast<std::size_t>(text.size())));
}
void wipe_text(std::string& text) {
    crypto::wipe(std::span(reinterpret_cast<std::uint8_t*>(text.data()), text.size()));
}

// 服务器上"登录设备"一栏显示的名字
QString device_name() { return QStringLiteral("%1（Windows）").arg(QSysInfo::machineHostName()); }

QString error_text(const VaultError& error) {
    return error.message.isEmpty() ? QStringLiteral("出错了（%1）").arg(error.code) : error.message;
}

// 结果统一异步回来：调用方不用担心回调在函数返回之前就执行
template <typename F>
void post(QObject* context, F&& function) {
    QMetaObject::invokeMethod(context, std::forward<F>(function), Qt::QueuedConnection);
}

QJsonObject read_protected_json(const QSettings& settings, const QString& key) {
    return QJsonDocument::fromJson(read_protected(settings, key).toUtf8()).object();
}

void write_protected_json(QSettings& settings, const QString& key, const QJsonObject& object) {
    write_protected(settings, key,
                    object.isEmpty() ? QString()
                                     : QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
}

std::optional<crypto::Key256> key_from_text(const QString& text) {
    std::string encoded = utf8(text);
    std::optional<crypto::Bytes> bytes = crypto::base64_decode(encoded, true);
    wipe_text(encoded);
    if (!bytes || bytes->size() != crypto::Key256{}.size()) {
        return std::nullopt;
    }
    crypto::Key256 key{};
    std::copy(bytes->begin(), bytes->end(), key.begin());
    crypto::wipe(*bytes);
    return key;
}

// 用文件钥匙解开元数据，组装成打开结果
std::expected<UnlockedFile, UnlockError> finish_unlock(const std::shared_ptr<crypto::StpencReader>& reader,
                                                       const crypto::Key256& file_key) {
    const std::optional<crypto::Bytes> meta = reader->unlock(file_key);
    if (!meta) {
        return std::unexpected(UnlockError{Kind::Failed, QStringLiteral("加密文件的文件头被改动过或者坏了，打不开")});
    }
    const QJsonObject json =
        QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char*>(meta->data()), static_cast<qsizetype>(meta->size())))
            .object();
    UnlockedFile file;
    file.reader = reader;
    file.file_key = file_key;
    file.name = json.value(QLatin1String("name")).toString();
    if (file.name.isEmpty()) {
        file.name = QStringLiteral("加密文件");
    }
    file.size = static_cast<qint64>(reader->size());
    file.modified = json.value(QLatin1String("mtime")).toInteger();
    file.file_id = from_utf8(reader->header().file_id);
    return file;
}

UnlockError unlock_error(Kind kind, const QString& message) { return UnlockError{kind, message}; }

}  // namespace

Vault::Vault(QObject* parent) : QObject(parent) {
    const QSettings settings;
    email_ = settings.value(kEmailKey).toString();
    if (!email_.isEmpty()) {
        client_.set_token(read_protected(settings, kTokenKey));
    }
    load_account();
}

Vault::~Vault() {
    if (pending_key_) {
        crypto::wipe(*pending_key_);
    }
}

QString Vault::account_group() const {
    // 邮箱里的 @ 和 . 不适合直接当注册表键名，用它的哈希
    const QByteArray hash = QCryptographicHash::hash(email_.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QStringLiteral("vault/accounts/") + QString::fromLatin1(hash);
}

void Vault::load_account() {
    has_key_ = false;
    key_check_.clear();
    if (email_.isEmpty()) {
        return;
    }
    {
        QSettings settings;
        settings.beginGroup(account_group());
        key_check_ = settings.value(kKeyCheckName).toString();
    }
    // 只确认这台电脑上有对得上的密钥，不把它留在内存里：用到时再解（load_user_key），用完清零
    if (std::optional<crypto::Key256> key = load_user_key()) {
        has_key_ = true;
        crypto::wipe(*key);
    }
}

std::optional<crypto::Key256> Vault::load_user_key() const {
    if (email_.isEmpty() || key_check_.isEmpty()) {
        return std::nullopt;
    }
    QSettings settings;
    settings.beginGroup(account_group());
    QByteArray text = read_protected_bytes(settings, kUserKeyName);
    auto parsed = crypto::parse_user_key(std::string_view(text.constData(), static_cast<std::size_t>(text.size())));
    wipe_text(text);
    if (!parsed) {
        return std::nullopt;
    }
    // 只认和服务器校验值对得上的密钥：设置被改过、换过账号的都不用
    std::optional<crypto::Key256> key;
    if (from_utf8(crypto::key_check(*parsed)) == key_check_) {
        key = *parsed;
    }
    crypto::wipe(*parsed);
    return key;
}

void Vault::call(const QByteArray& method, const QString& path, const QJsonObject& body, QObject* context,
                 VaultCallback callback) {
    client_.call(method, path, body, context,
                 [self = QPointer<Vault>(this), callback = std::move(callback)](const VaultResult& result) {
                     if (self && !result && result.error().status == 401 && self->logged_in()) {
                         // 令牌失效（半年没用，或者在别处改了密码）：退出登录。密钥留着，重新登录后接着用
                         self->client_.set_token({});
                         QSettings().remove(kTokenKey);
                         emit self->account_changed();
                     }
                     callback(result);
                 });
}

// ============================================================================
// 账号
// ============================================================================

void Vault::send_code(const QString& email, bool reset, QObject* context, Done done) {
    const QJsonObject body{{QStringLiteral("email"), email.trimmed()},
                           {QStringLiteral("purpose"), reset ? QStringLiteral("reset") : QStringLiteral("register")}};
    call("POST", QStringLiteral("/auth/code"), body, context,
         [done = std::move(done)](const VaultResult& result) { done(result ? QString() : error_text(result.error())); });
}

void Vault::apply_login(const QJsonObject& result) {
    const QJsonObject user = result.value(QLatin1String("user")).toObject();
    client_.set_token(result.value(QLatin1String("token")).toString());
    email_ = user.value(QLatin1String("email")).toString();
    QSettings settings;
    write_protected(settings, kTokenKey, client_.token());
    settings.setValue(kEmailKey, email_);
    settings.beginGroup(account_group());
    const QString check = user.value(QLatin1String("key_check")).toString();  // 没设置过时服务器给 null
    if (check.isEmpty()) {
        settings.remove(kKeyCheckName);
    } else {
        settings.setValue(kKeyCheckName, check);
    }
    settings.endGroup();
    load_account();
    emit account_changed();
}

void Vault::sign_up(const QString& email, const QString& code, const QString& password, QObject* context, Done done) {
    const QJsonObject body{{QStringLiteral("email"), email.trimmed()},
                           {QStringLiteral("code"), code.trimmed()},
                           {QStringLiteral("password"), password},
                           {QStringLiteral("device"), device_name()}};
    call("POST", QStringLiteral("/auth/register"), body, context,
         [this, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(error_text(result.error()));
                 return;
             }
             apply_login(*result);
             done({});
         });
}

void Vault::reset_password(const QString& email, const QString& code, const QString& password, QObject* context,
                           Done done) {
    const QJsonObject body{{QStringLiteral("email"), email.trimmed()},
                           {QStringLiteral("code"), code.trimmed()},
                           {QStringLiteral("password"), password},
                           {QStringLiteral("device"), device_name()}};
    call("POST", QStringLiteral("/auth/reset"), body, context,
         [this, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(error_text(result.error()));
                 return;
             }
             apply_login(*result);
             done({});
         });
}

void Vault::sign_in(const QString& email, const QString& password, QObject* context, Done done) {
    const QJsonObject body{{QStringLiteral("email"), email.trimmed()},
                           {QStringLiteral("password"), password},
                           {QStringLiteral("device"), device_name()}};
    call("POST", QStringLiteral("/auth/login"), body, context,
         [this, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(error_text(result.error()));
                 return;
             }
             apply_login(*result);
             done({});
         });
}

void Vault::sign_out(bool forget_key) {
    if (logged_in()) {
        // 通知服务器作废这个令牌；发不出去也无所谓，本机已经不再保存它
        client_.call("POST", QStringLiteral("/auth/logout"), {}, this, [](const VaultResult&) {});
    }
    QSettings settings;
    if (forget_key && !email_.isEmpty()) {
        settings.remove(account_group());
    }
    settings.remove(kTokenKey);
    settings.remove(kEmailKey);
    client_.set_token({});
    email_.clear();
    if (pending_key_) {
        crypto::wipe(*pending_key_);
    }
    pending_key_.reset();
    load_account();  // 邮箱已清空：密钥、校验值都清掉
    emit account_changed();
}

void Vault::refresh(QObject* context, Done done) {
    if (!logged_in()) {
        post(context, [done = std::move(done)] { done(QStringLiteral("还没有登录")); });
        return;
    }
    call("GET", QStringLiteral("/me"), {}, context, [this, done = std::move(done)](const VaultResult& result) {
        if (!result) {
            done(error_text(result.error()));
            return;
        }
        const QString check = result->value(QLatin1String("user")).toObject().value(QLatin1String("key_check")).toString();
        if (check != key_check_) {
            QSettings settings;
            settings.beginGroup(account_group());
            if (check.isEmpty()) {
                settings.remove(kKeyCheckName);
            } else {
                settings.setValue(kKeyCheckName, check);
            }
            settings.endGroup();
            load_account();
            emit account_changed();
        }
        done({});
    });
}

// ============================================================================
// 密钥
// ============================================================================

QString Vault::generate_key() {
    pending_key_ = crypto::random_key();
    std::string text = crypto::format_user_key(*pending_key_);
    QString shown = from_utf8(text);
    wipe_text(text);
    return shown;
}

void Vault::commit_new_key(QObject* context, Done done) {
    if (!pending_key_ || !logged_in()) {
        post(context, [done = std::move(done)] { done(QStringLiteral("请先登录，再生成密钥")); });
        return;
    }
    const SharedKey key = make_wiping_key(*pending_key_);
    const QString check = from_utf8(crypto::key_check(*key));
    call("PUT", QStringLiteral("/me/key-check"), {{QStringLiteral("key_check"), check}}, context,
         [this, key, check, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 if (result.error().code == QLatin1String("key_already_set")) {
                     done(QStringLiteral("这个账号已经在别的电脑上设置过密钥了。请改用「输入已有的密钥」，输入当时保存的那一把"));
                     return;
                 }
                 done(error_text(result.error()));
                 return;
             }
             key_check_ = check;
             {
                 QSettings settings;
                 settings.beginGroup(account_group());
                 settings.setValue(kKeyCheckName, check);
             }
             store_user_key(*key);
             if (pending_key_) {
                 crypto::wipe(*pending_key_);
                 pending_key_.reset();
             }
             emit account_changed();
             done({});
         });
}

QString Vault::enter_key(const QString& text) {
    if (!logged_in()) {
        return QStringLiteral("请先登录");
    }
    std::string typed = utf8(text);
    auto key = crypto::parse_user_key(typed);
    wipe_text(typed);
    if (!key) {
        return from_utf8(key.error());
    }
    if (key_check_.isEmpty()) {
        return QStringLiteral("这个账号还没有设置过密钥，请改用「生成密钥」");
    }
    if (from_utf8(crypto::key_check(*key)) != key_check_) {
        crypto::wipe(*key);
        return QStringLiteral("这把密钥不是这个账号的：请确认登录的账号没错，或者检查有没有抄错");
    }
    store_user_key(*key);
    crypto::wipe(*key);
    emit account_changed();
    return {};
}

void Vault::store_user_key(const crypto::Key256& key) {
    QSettings settings;
    settings.beginGroup(account_group());
    std::string text = crypto::format_user_key(key);
    QString plain = from_utf8(text);
    write_protected(settings, kUserKeyName, plain);  // 里面转成的 UTF-8 字节加密后就清零
    wipe_text(text);
    plain.fill(QLatin1Char('0'));  // QString 没有清零的办法，用 fill 在原地覆盖（这时只有它自己引用这块内存）
    has_key_ = true;
}

// ============================================================================
// 打开加密文件
// ============================================================================

void Vault::unlock(const QString& path, QObject* context, UnlockCallback callback) {
    std::shared_ptr<crypto::StpencReader> reader;
    try {
        reader = std::make_shared<crypto::StpencReader>(fs_path(path));
    } catch (const std::exception& e) {
        post(context, [callback = std::move(callback), message = from_utf8(e.what())] {
            callback(std::unexpected(unlock_error(Kind::Failed, message)));
        });
        return;
    }
    if (!logged_in()) {
        post(context, [callback = std::move(callback)] {
            callback(std::unexpected(unlock_error(
                Kind::NotLoggedIn, QStringLiteral("打开加密文件要先登录 ST-Player 账号（每次打开都要联网验证权限）"))));
        });
        return;
    }

    // 这台电脑上领取过这个文件的分享：按分享打开。有好几个时，永久的、到期晚的先试
    const QString file_id = from_utf8(reader->header().file_id);
    QSettings settings;
    settings.beginGroup(account_group());
    const QJsonObject received = read_protected_json(settings, kReceivedName);
    std::vector<std::pair<qint64, QString>> candidates;
    for (auto it = received.begin(); it != received.end(); ++it) {
        const QJsonObject record = it.value().toObject();
        if (record.value(QLatin1String("file")).toString() == file_id) {
            const qint64 expires = record.value(QLatin1String("expires")).toInteger();
            candidates.emplace_back(expires == 0 ? std::numeric_limits<qint64>::max() : expires, it.key());
        }
    }
    std::ranges::sort(candidates, std::greater<>());
    QStringList share_ids;
    for (const auto& candidate : candidates) {
        share_ids << candidate.second;
    }
    if (!share_ids.isEmpty()) {
        open_shared(reader, share_ids, context, std::move(callback));
    } else {
        open_owned(reader, context, std::move(callback));
    }
}

void Vault::open_owned(const std::shared_ptr<crypto::StpencReader>& reader, QObject* context,
                       UnlockCallback callback) {
    const QString file_id = from_utf8(reader->header().file_id);
    call("POST", QStringLiteral("/files/%1/open").arg(file_id), {}, context,
         [this, reader, file_id, context, callback = std::move(callback)](const VaultResult& result) {
             if (!result) {
                 const VaultError& error = result.error();
                 if (error.code == QLatin1String("no_file")) {
                     // 不是自己的文件：看看是不是在别的电脑上领取过它的分享
                     call("GET", QStringLiteral("/shares/received"), {}, context,
                          [file_id, callback](const VaultResult& shares) {
                              bool received = false;
                              if (shares) {
                                  for (const QJsonValue& value : shares->value(QLatin1String("shares")).toArray()) {
                                      const QJsonObject share = value.toObject();
                                      received = received || (share.value(QLatin1String("file_id")).toString() == file_id &&
                                                              share.value(QLatin1String("active")).toBool());
                                  }
                              }
                              callback(std::unexpected(
                                  received ? unlock_error(Kind::ShareKeyMissing,
                                                          QStringLiteral("你在别的电脑上领取过这个文件的分享，这台电脑上还要再粘贴一次分享链接"))
                                           : unlock_error(Kind::NeedShare,
                                                          QStringLiteral("这个加密文件不是你加密的，也还没有人分享给你。\n"
                                                                         "请向文件的主人要分享链接和提取码，在「加密 → 打开分享链接」里领取。"))));
                          });
                     return;
                 }
                 if (error.code == QLatin1String("revoked")) {
                     callback(std::unexpected(unlock_error(Kind::Denied, QStringLiteral("这个文件已经被作废，谁都打不开了"))));
                     return;
                 }
                 callback(std::unexpected(
                     unlock_error(error.status == 401 ? Kind::NotLoggedIn : Kind::Failed, error_text(error))));
                 return;
             }
             std::optional<crypto::Key256> user_key = load_user_key();  // 用到时才解出来，下面用完就清零
             if (!user_key) {
                 callback(std::unexpected(unlock_error(
                     Kind::NeedKey, QStringLiteral("这是你加密的文件，但这台电脑上还没有你的密钥。输入当初保存的密钥就能打开"))));
                 return;
             }
             // 先用文件头里那份钥匙；万一它坏了，再试服务器上存的那份
             std::optional<crypto::Key256> file_key;
             if (const auto secret = from_b64(result->value(QLatin1String("server_secret")))) {
                 file_key = crypto::unwrap_owner_key(*user_key, *secret, utf8(file_id), reader->header().owner_wrapped_key);
                 if (!file_key) {
                     if (const auto copy = from_b64(result->value(QLatin1String("wrapped_key")))) {
                         file_key = crypto::unwrap_owner_key(*user_key, *secret, utf8(file_id), *copy);
                     }
                 }
             }
             crypto::wipe(*user_key);
             if (!file_key) {
                 callback(std::unexpected(unlock_error(Kind::Failed, QStringLiteral("解不开这个文件的钥匙：文件可能被改动过"))));
                 return;
             }
             auto unlocked = finish_unlock(reader, *file_key);
             crypto::wipe(*file_key);
             if (unlocked) {
                 unlocked->owner = true;
             }
             callback(unlocked);
         });
}

void Vault::open_shared(const std::shared_ptr<crypto::StpencReader>& reader, const QStringList& share_ids,
                        QObject* context, UnlockCallback callback) {
    const QString share_id = share_ids.first();
    const QStringList rest = share_ids.mid(1);
    QSettings settings;
    settings.beginGroup(account_group());
    const QJsonObject record = read_protected_json(settings, kReceivedName).value(share_id).toObject();
    std::optional<crypto::Key256> parsed = key_from_text(record.value(QLatin1String("key")).toString());
    const SharedKey share_key = parsed ? make_wiping_key(*parsed) : nullptr;
    if (parsed) {
        crypto::wipe(*parsed);
    }
    const QString owner = record.value(QLatin1String("owner")).toString();

    call("POST", QStringLiteral("/shares/%1/open").arg(share_id), {}, context,
         [this, reader, share_id, rest, share_key, owner, context,
          callback = std::move(callback)](const VaultResult& result) mutable {
             if (!result) {
                 const VaultError& error = result.error();
                 if (error.code == QLatin1String("not_member") || error.code == QLatin1String("no_share")) {
                     // 服务器上已经没有这条领取记录了，本机的也删掉
                     QSettings settings;
                     settings.beginGroup(account_group());
                     QJsonObject received = read_protected_json(settings, kReceivedName);
                     received.remove(share_id);
                     write_protected_json(settings, kReceivedName, received);
                 }
                 // 这个分享不能用了（过期、取消），同一个文件还有别的分享就接着试；网络不通、没登录就不必再试
                 if (!rest.isEmpty() && error.status != 0 && error.status != 401) {
                     open_shared(reader, rest, context, std::move(callback));
                     return;
                 }
                 Kind kind = Kind::Failed;
                 QString message = error_text(error);
                 if (error.status == 401) {
                     kind = Kind::NotLoggedIn;
                 } else if (error.code == QLatin1String("share_expired") || error.code == QLatin1String("share_cancelled")) {
                     kind = Kind::Denied;
                     message += QStringLiteral("。想继续看，请让分享人重新分享一次");
                 } else if (error.code == QLatin1String("no_share") || error.code == QLatin1String("revoked")) {
                     kind = Kind::Denied;
                 } else if (error.code == QLatin1String("not_member")) {
                     kind = Kind::NeedShare;
                 }
                 callback(std::unexpected(unlock_error(kind, message)));
                 return;
             }
             std::optional<crypto::Key256> file_key;
             const auto secret = from_b64(result->value(QLatin1String("share_secret")));
             const auto wrapped = from_b64(result->value(QLatin1String("wrapped_key")));
             if (share_key && secret && wrapped) {
                 file_key = crypto::unwrap_share_key(*share_key, *secret, utf8(share_id), *wrapped);
             }
             if (!file_key) {
                 callback(std::unexpected(unlock_error(
                     Kind::ShareKeyMissing, QStringLiteral("保存的分享密钥不对，请重新粘贴一次完整的分享链接"))));
                 return;
             }
             auto unlocked = finish_unlock(reader, *file_key);
             crypto::wipe(*file_key);
             if (unlocked) {
                 // 别人分享的不需要解密另存为：文件钥匙不留，内存里只剩读取器自己用的内容密钥
                 crypto::wipe(unlocked->file_key);
                 unlocked->owner = false;
                 unlocked->share_id = share_id;
                 unlocked->owner_email = owner;
                 unlocked->expires_at = result->value(QLatin1String("expires_at")).toInteger();
             }
             callback(unlocked);
         });
}

// ============================================================================
// 加密、我的文件
// ============================================================================

void Vault::register_file(const QString& name, qint64 size, QObject* context, Then<NewVaultFile> done) {
    std::optional<crypto::Key256> loaded = logged_in() ? load_user_key() : std::nullopt;
    if (!loaded) {
        post(context, [done = std::move(done)] { done(std::unexpected(QStringLiteral("请先登录并设置密钥"))); });
        return;
    }
    const SharedKey user_key = make_wiping_key(*loaded);
    crypto::wipe(*loaded);
    const QJsonObject body{{QStringLiteral("name_enc"), b64(crypto::seal_owner_name(*user_key, utf8(name)))},
                           {QStringLiteral("size"), size}};
    call("POST", QStringLiteral("/files"), body, context,
         [this, user_key, context, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(std::unexpected(error_text(result.error())));
                 return;
             }
             NewVaultFile file;
             file.file_id = result->value(QLatin1String("file_id")).toString();
             const auto secret = from_b64(result->value(QLatin1String("server_secret")));
             if (file.file_id.isEmpty() || !secret || secret->size() != 32) {
                 done(std::unexpected(QStringLiteral("服务器的回应不对，请稍后再试")));
                 return;
             }
             file.file_key = crypto::random_key();
             file.owner_wrapped_key = crypto::wrap_owner_key(*user_key, *secret, utf8(file.file_id), file.file_key);
             // 服务器上也存一份包好的钥匙：以后不带着文件也能在"我的加密文件"里分享它
             call("PUT", QStringLiteral("/files/%1/wrapped-key").arg(file.file_id),
                  {{QStringLiteral("wrapped_key"), b64(file.owner_wrapped_key)}}, context,
                  [file, done](const VaultResult& saved) {
                      if (!saved) {
                          done(std::unexpected(error_text(saved.error())));
                          return;
                      }
                      done(file);
                  });
         });
}

void Vault::remember_path(const QString& file_id, const QString& path) {
    if (email_.isEmpty() || file_id.isEmpty()) {
        return;
    }
    QSettings settings;
    settings.beginGroup(account_group());
    settings.beginGroup(kPathsName);
    settings.setValue(file_id, path);
}

void Vault::list_files(QObject* context, Then<QList<VaultFile>> done) {
    call("GET", QStringLiteral("/files"), {}, context, [this, done = std::move(done)](const VaultResult& result) {
        if (!result) {
            done(std::unexpected(error_text(result.error())));
            return;
        }
        QSettings settings;
        settings.beginGroup(account_group());
        settings.beginGroup(kPathsName);
        std::optional<crypto::Key256> user_key = load_user_key();  // 解文件名用，列表出来就清零
        QList<VaultFile> files;
        for (const QJsonValue& value : result->value(QLatin1String("files")).toArray()) {
            const QJsonObject item = value.toObject();
            if (!item.value(QLatin1String("has_key")).toBool()) {
                continue;  // 登记了但钥匙没存上（当时断网，文件也没加密成），对用户没有意义
            }
            VaultFile file;
            file.id = item.value(QLatin1String("file_id")).toString();
            if (user_key) {
                if (const auto sealed = from_b64(item.value(QLatin1String("name_enc")))) {
                    if (const auto name = crypto::open_owner_name(*user_key, *sealed)) {
                        file.name = from_utf8(*name);
                    }
                }
            }
            if (file.name.isEmpty()) {
                file.name = QStringLiteral("（这台电脑上没有密钥，看不到文件名）");
            }
            file.size = item.value(QLatin1String("size")).toInteger();
            file.created_at = item.value(QLatin1String("created_at")).toInteger();
            file.revoked = item.value(QLatin1String("revoked")).toBool();
            file.open_count = item.value(QLatin1String("open_count")).toInt();
            file.last_open = item.value(QLatin1String("last_open")).toInteger();
            file.active_shares = item.value(QLatin1String("active_shares")).toInt();
            file.local_path = settings.value(file.id).toString();
            files << file;
        }
        if (user_key) {
            crypto::wipe(*user_key);
        }
        done(files);
    });
}

void Vault::revoke_file(const QString& file_id, QObject* context, Done done) {
    call("DELETE", QStringLiteral("/files/%1").arg(file_id), {}, context,
         [done = std::move(done)](const VaultResult& result) { done(result ? QString() : error_text(result.error())); });
}

// ============================================================================
// 分享
// ============================================================================

void Vault::create_share(const QString& file_id, const QString& name, int days, QObject* context,
                         Then<NewShare> done) {
    std::optional<crypto::Key256> loaded = logged_in() ? load_user_key() : std::nullopt;
    if (!loaded) {
        post(context, [done = std::move(done)] { done(std::unexpected(QStringLiteral("请先登录并设置密钥"))); });
        return;
    }
    const SharedKey user_key = make_wiping_key(*loaded);
    crypto::wipe(*loaded);
    // 第一步：解出文件钥匙。用服务器上存的那份，不用带着文件（为分享取钥匙不算打开次数）
    call("POST", QStringLiteral("/files/%1/open").arg(file_id), {{QStringLiteral("purpose"), QStringLiteral("share")}},
         context, [this, user_key, file_id, name, days, context, done = std::move(done)](const VaultResult& opened) {
             if (!opened) {
                 done(std::unexpected(error_text(opened.error())));
                 return;
             }
             const auto secret = from_b64(opened->value(QLatin1String("server_secret")));
             const auto wrapped = from_b64(opened->value(QLatin1String("wrapped_key")));
             std::optional<crypto::Key256> file_key;
             if (secret && wrapped) {
                 file_key = crypto::unwrap_owner_key(*user_key, *secret, utf8(file_id), *wrapped);
             }
             if (!file_key) {
                 done(std::unexpected(QStringLiteral("解不开这个文件的钥匙：服务器上存的那份和你的密钥对不上")));
                 return;
             }
             const SharedKey key = make_wiping_key(*file_key);
             crypto::wipe(*file_key);
             // 第二步：建分享，拿到分享编号、提取码和服务端分享密钥
             call("POST", QStringLiteral("/files/%1/shares").arg(file_id), {{QStringLiteral("days"), days}}, context,
                  [this, key, file_id, name, context, done](const VaultResult& created) {
                      if (!created) {
                          done(std::unexpected(error_text(created.error())));
                          return;
                      }
                      NewShare share;
                      share.id = created->value(QLatin1String("share_id")).toString();
                      share.code = created->value(QLatin1String("code")).toString();
                      share.expires_at = created->value(QLatin1String("expires_at")).toInteger();
                      const QString url = created->value(QLatin1String("url")).toString();
                      const auto share_secret = from_b64(created->value(QLatin1String("share_secret")));
                      if (share.id.isEmpty() || url.isEmpty() || !share_secret) {
                          done(std::unexpected(QStringLiteral("服务器的回应不对，请稍后再试")));
                          return;
                      }
                      // 第三步：用只放在链接里的分享密钥把文件钥匙重新包一层，交给服务器保存
                      crypto::Key256 share_key = crypto::random_key();
                      share.link = from_utf8(crypto::make_share_link(utf8(url), share_key));
                      const QJsonObject body{
                          {QStringLiteral("wrapped_key"),
                           b64(crypto::wrap_share_key(share_key, *share_secret, utf8(share.id), *key))},
                          {QStringLiteral("name_enc"), b64(crypto::seal_share_name(share_key, utf8(name)))}};
                      crypto::wipe(share_key);  // 分享密钥只该在链接里，内存里这份用完就清
                      call("PUT", QStringLiteral("/shares/%1/key").arg(share.id), body, context,
                           [this, share, file_id, done](const VaultResult& saved) {
                               if (!saved) {
                                   // 钥匙没存上的分享谁也用不了，顺手取消掉，免得列表里留着一条
                                   call("DELETE", QStringLiteral("/shares/%1").arg(share.id), {}, this,
                                        [](const VaultResult&) {});
                                   done(std::unexpected(error_text(saved.error())));
                                   return;
                               }
                               // 链接和提取码记在本机：以后在分享记录里还能再复制（服务器只有提取码的哈希，没有分享密钥）
                               QSettings settings;
                               settings.beginGroup(account_group());
                               QJsonObject mine = read_protected_json(settings, kCreatedName);
                               mine.insert(share.id, QJsonObject{{QStringLiteral("link"), share.link},
                                                                 {QStringLiteral("code"), share.code},
                                                                 {QStringLiteral("file"), file_id}});
                               write_protected_json(settings, kCreatedName, mine);
                               done(share);
                           });
                  });
         });
}

void Vault::list_shares(const QString& file_id, QObject* context, Then<QList<VaultShare>> done) {
    call("GET", QStringLiteral("/files/%1/shares").arg(file_id), {}, context,
         [this, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(std::unexpected(error_text(result.error())));
                 return;
             }
             QSettings settings;
             settings.beginGroup(account_group());
             const QJsonObject mine = read_protected_json(settings, kCreatedName);
             QList<VaultShare> shares;
             for (const QJsonValue& value : result->value(QLatin1String("shares")).toArray()) {
                 const QJsonObject item = value.toObject();
                 VaultShare share;
                 share.id = item.value(QLatin1String("share_id")).toString();
                 share.created_at = item.value(QLatin1String("created_at")).toInteger();
                 share.expires_at = item.value(QLatin1String("expires_at")).toInteger();
                 share.cancelled = item.value(QLatin1String("cancelled")).toBool();
                 const QJsonObject local = mine.value(share.id).toObject();
                 share.link = local.value(QLatin1String("link")).toString();
                 share.code = local.value(QLatin1String("code")).toString();
                 for (const QJsonValue& m : item.value(QLatin1String("members")).toArray()) {
                     const QJsonObject member = m.toObject();
                     share.members << ShareMember{member.value(QLatin1String("email")).toString(),
                                                  member.value(QLatin1String("accepted_at")).toInteger(),
                                                  member.value(QLatin1String("open_count")).toInt(),
                                                  member.value(QLatin1String("last_open")).toInteger()};
                 }
                 shares << share;
             }
             done(shares);
         });
}

void Vault::cancel_share(const QString& share_id, QObject* context, Done done) {
    call("DELETE", QStringLiteral("/shares/%1").arg(share_id), {}, context,
         [done = std::move(done)](const VaultResult& result) { done(result ? QString() : error_text(result.error())); });
}

void Vault::accept_share(const QString& text, const QString& code, QObject* context, Then<AcceptedShare> done) {
    if (!logged_in()) {
        post(context, [done = std::move(done)] { done(std::unexpected(QStringLiteral("请先登录"))); });
        return;
    }
    std::optional<crypto::ShareLink> link = crypto::parse_share_text(utf8(text));
    if (!link) {
        post(context, [done = std::move(done)] {
            done(std::unexpected(QStringLiteral("没认出分享链接：请把对方发来的链接完整地粘贴进来（# 后面那一长串也要）")));
        });
        return;
    }
    QString share_code = code.trimmed().toLower();
    if (share_code.isEmpty()) {
        share_code = from_utf8(link->code);
    }
    if (share_code.size() != 4) {
        post(context, [done = std::move(done)] { done(std::unexpected(QStringLiteral("请输入 4 位提取码"))); });
        return;
    }
    const QString share_id = from_utf8(link->share_id);
    const SharedKey share_key = make_wiping_key(link->key);
    crypto::wipe(link->key);
    call("POST", QStringLiteral("/shares/%1/accept").arg(share_id), {{QStringLiteral("code"), share_code}}, context,
         [this, share_id, share_key, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(std::unexpected(error_text(result.error())));
                 return;
             }
             // 先确认链接里的分享密钥真能解开文件钥匙：复制漏了几个字符的链接在这里就能发现
             const auto secret = from_b64(result->value(QLatin1String("share_secret")));
             const auto wrapped = from_b64(result->value(QLatin1String("wrapped_key")));
             std::optional<crypto::Key256> file_key;
             if (secret && wrapped) {
                 file_key = crypto::unwrap_share_key(*share_key, *secret, utf8(share_id), *wrapped);
             }
             if (!file_key) {
                 done(std::unexpected(QStringLiteral("链接里的分享密钥不对：可能复制得不完整，请让对方重新发一次链接")));
                 return;
             }
             crypto::wipe(*file_key);
             AcceptedShare accepted;
             accepted.share_id = share_id;
             accepted.file_id = result->value(QLatin1String("file_id")).toString();
             accepted.owner_email = result->value(QLatin1String("owner_email")).toString();
             accepted.expires_at = result->value(QLatin1String("expires_at")).toInteger();
             if (const auto sealed = from_b64(result->value(QLatin1String("name_enc")))) {
                 if (const auto name = crypto::open_share_name(*share_key, *sealed)) {
                     accepted.name = from_utf8(*name);
                 }
             }
             QSettings settings;
             settings.beginGroup(account_group());
             QJsonObject received = read_protected_json(settings, kReceivedName);
             received.insert(share_id, QJsonObject{{QStringLiteral("key"), from_utf8(crypto::base64_encode(*share_key, true))},
                                                   {QStringLiteral("file"), accepted.file_id},
                                                   {QStringLiteral("name"), accepted.name},
                                                   {QStringLiteral("owner"), accepted.owner_email},
                                                   {QStringLiteral("expires"), accepted.expires_at}});
             write_protected_json(settings, kReceivedName, received);
             done(accepted);
         });
}

void Vault::list_received(QObject* context, Then<QList<ReceivedShare>> done) {
    call("GET", QStringLiteral("/shares/received"), {}, context,
         [this, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(std::unexpected(error_text(result.error())));
                 return;
             }
             QSettings settings;
             settings.beginGroup(account_group());
             const QJsonObject local = read_protected_json(settings, kReceivedName);
             QList<ReceivedShare> shares;
             for (const QJsonValue& value : result->value(QLatin1String("shares")).toArray()) {
                 const QJsonObject item = value.toObject();
                 ReceivedShare share;
                 share.id = item.value(QLatin1String("share_id")).toString();
                 share.file_id = item.value(QLatin1String("file_id")).toString();
                 share.owner_email = item.value(QLatin1String("owner_email")).toString();
                 share.expires_at = item.value(QLatin1String("expires_at")).toInteger();
                 share.accepted_at = item.value(QLatin1String("accepted_at")).toInteger();
                 share.active = item.value(QLatin1String("active")).toBool();
                 // 文件名只有带着分享密钥才看得到（服务器上是加密的）
                 if (auto key = key_from_text(local.value(share.id).toObject().value(QLatin1String("key")).toString())) {
                     if (const auto sealed = from_b64(item.value(QLatin1String("name_enc")))) {
                         if (const auto name = crypto::open_share_name(*key, *sealed)) {
                             share.name = from_utf8(*name);
                         }
                     }
                     crypto::wipe(*key);  // 只为解文件名，解完就清
                 }
                 shares << share;
             }
             done(shares);
         });
}

// ============================================================================
// 跟着账号同步的数据
// ============================================================================

void Vault::sync_pull(const QString& kind, QObject* context, Then<SyncBlob> done) {
    call("GET", QStringLiteral("/sync/%1").arg(kind), {}, context,
         [this, kind, done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 // 404 not_found：服务器还没有这种同步数据（新加的 lives 碰上没升级的服务器），调用方跳过这一种
                 done(std::unexpected(result.error().code == QLatin1String("not_found") ? kSyncUnsupported
                                                                                         : error_text(result.error())));
                 return;
             }
             SyncBlob blob;
             blob.rev = result->value(QLatin1String("rev")).toInteger();
             const QJsonValue data = result->value(QLatin1String("data"));
             if (data.isNull()) {
                 done(blob);  // 这个账号还没同步过这种数据
                 return;
             }
             const std::optional<crypto::Bytes> sealed = from_b64(data);
             std::optional<crypto::Key256> key = load_user_key();
             if (!sealed || !key) {
                 if (key) {
                     crypto::wipe(*key);
                 }
                 done(std::unexpected(QStringLiteral("这台电脑上没有密钥，或者服务器上的数据坏了")));
                 return;
             }
             const std::optional<std::string> plain = crypto::open_sync_data(*key, utf8(kind), *sealed);
             crypto::wipe(*key);
             if (!plain) {
                 done(std::unexpected(QStringLiteral("解不开服务器上的同步数据（密钥对不上）")));
                 return;
             }
             // 上传前压缩过（观看记录几十条，压完小一大半）
             blob.data = qUncompress(QByteArray(plain->data(), static_cast<qsizetype>(plain->size())));
             done(blob);
         });
}

void Vault::sync_push(const QString& kind, qint64 base_rev, const QByteArray& data, QObject* context,
                      Then<qint64> done) {
    std::optional<crypto::Key256> key = load_user_key();
    if (!key) {
        post(context, [done = std::move(done)] { done(std::unexpected(QStringLiteral("这台电脑上没有密钥"))); });
        return;
    }
    const QByteArray packed = qCompress(data, 9);
    const crypto::Bytes sealed =
        crypto::seal_sync_data(*key, utf8(kind), std::string_view(packed.constData(), static_cast<std::size_t>(packed.size())));
    crypto::wipe(*key);
    const QJsonObject body{{QStringLiteral("base_rev"), base_rev}, {QStringLiteral("data"), b64(sealed)}};
    call("PUT", QStringLiteral("/sync/%1").arg(kind), body, context,
         [done = std::move(done)](const VaultResult& result) {
             if (!result) {
                 done(std::unexpected(result.error().code == kSyncConflict ? kSyncConflict
                                                                            : error_text(result.error())));
                 return;
             }
             done(result->value(QLatin1String("rev")).toInteger());
         });
}

}  // namespace mp::ui

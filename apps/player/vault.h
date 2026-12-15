#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include <expected>
#include <functional>
#include <memory>
#include <optional>

#include "crypto/primitives.h"
#include "vault_client.h"

namespace mp::crypto {
class StpencReader;
}

namespace mp::ui {

// 打开以后的加密文件
struct UnlockedFile {
    std::shared_ptr<crypto::StpencReader> reader;  // 已解锁，可以读明文
    // 文件钥匙：只有自己的文件才留着（解密另存为时要另开一个读取器）；别人分享的打开后马上清零，
    // 内存里只剩读取器自己用的内容密钥，关掉文件就没了
    crypto::Key256 file_key{};
    QString name;               // 原来的文件名（如 "旅行.mp4"），按它的扩展名决定怎么显示
    qint64 size = 0;            // 原文件的大小（字节）
    qint64 modified = 0;        // 原文件的修改时间（UNIX 秒），没有为 0
    bool owner = false;         // 自己加密的（可以解密另存为、分享）；false 是别人分享的，只能看
    QString file_id;
    QString share_id;           // 通过分享打开时的分享编号
    QString owner_email;        // 通过分享打开时：分享人
    qint64 expires_at = 0;      // 通过分享打开时：分享到期时间（UNIX 秒），0 表示永久
};

// 打不开的原因：界面按 kind 决定下一步（弹登录框、输入密钥、去领取分享……）
struct UnlockError {
    enum class Kind {
        NotLoggedIn,      // 没登录
        NeedKey,          // 是自己的文件，但这台电脑上还没有密钥
        NeedShare,        // 不是自己的文件，也没领取过分享
        ShareKeyMissing,  // 在别的电脑上领取过分享，这台电脑上没有分享密钥（要重新粘贴一次链接）
        Denied,           // 作废了、过期了、分享被取消了：再试也没用
        Failed,           // 文件坏了、网络不通等
    };
    Kind kind = Kind::Failed;
    QString message;
};

// "我加密的"列表里的一项
struct VaultFile {
    QString id;
    QString name;
    qint64 size = 0;
    qint64 created_at = 0;
    bool revoked = false;
    int open_count = 0;
    qint64 last_open = 0;
    int active_shares = 0;
    QString local_path;  // 这台电脑上加密或打开过时记下的位置（可能已经被挪走），没有为空
};

// 领取了分享的人
struct ShareMember {
    QString email;
    qint64 accepted_at = 0;
    int open_count = 0;
    qint64 last_open = 0;
};

// 一个文件的一次分享
struct VaultShare {
    QString id;
    qint64 created_at = 0;
    qint64 expires_at = 0;  // 0 表示永久
    bool cancelled = false;
    QString link;  // 在这台电脑上创建时记下的完整链接（含分享密钥），别的电脑上创建的为空
    QString code;  // 提取码（同上）
    QList<ShareMember> members;
};

// "分享给我的"列表里的一项
struct ReceivedShare {
    QString id;
    QString file_id;
    QString name;  // 这台电脑上没有这个分享的密钥时为空
    QString owner_email;
    qint64 expires_at = 0;
    qint64 accepted_at = 0;
    bool active = false;  // 还能打开（没过期、没取消、文件没作废）
};

// 新登记的加密文件：文件编号、文件钥匙、写进文件头的那份包好的钥匙
struct NewVaultFile {
    QString file_id;
    crypto::Key256 file_key{};
    crypto::Bytes owner_wrapped_key;
};

// 新建的分享
struct NewShare {
    QString id;
    QString link;
    QString code;
    qint64 expires_at = 0;
};

// 领取成功的分享
struct AcceptedShare {
    QString share_id;
    QString file_id;
    QString name;
    QString owner_email;
    qint64 expires_at = 0;
};

// 账号、密钥和加密文件的钥匙：所有和钥匙服务器打交道的事都在这里，界面只管显示。
// 登录令牌、用户密钥、领取的分享密钥都用 DPAPI 加密存在设置里（只有当前 Windows 用户能解开）。
// 密钥按账号分开存：同一台电脑换个账号登录，用不到上一个账号的密钥。
// 所有操作都是异步的，结果回到界面线程；context 销毁后回调不再调用
class Vault : public QObject {
    Q_OBJECT

public:
    using Done = std::function<void(const QString& error)>;  // 成功时 error 为空
    template <typename T>
    using Then = std::function<void(const std::expected<T, QString>& result)>;

    explicit Vault(QObject* parent = nullptr);
    ~Vault() override;

    Vault(const Vault&) = delete;
    Vault& operator=(const Vault&) = delete;

    // ---- 状态 ----
    [[nodiscard]] bool logged_in() const noexcept { return !client_.token().isEmpty(); }
    [[nodiscard]] const QString& email() const noexcept { return email_; }
    // 账号在服务器上已经设置过密钥（在这台或者别的电脑上）
    [[nodiscard]] bool account_has_key() const noexcept { return !key_check_.isEmpty(); }
    // 这台电脑上有这个账号的密钥：能加密、能打开自己的文件
    [[nodiscard]] bool has_key() const noexcept { return has_key_; }

    // ---- 账号 ----
    void send_code(const QString& email, bool reset, QObject* context, Done done);
    void sign_up(const QString& email, const QString& code, const QString& password, QObject* context, Done done);
    void reset_password(const QString& email, const QString& code, const QString& password, QObject* context,
                        Done done);
    void sign_in(const QString& email, const QString& password, QObject* context, Done done);
    // 退出登录。forget_key：同时删掉这台电脑上保存的密钥和领取的分享（电脑要给别人用时）
    void sign_out(bool forget_key);
    // 联网核对登录状态和密钥状态（比如在别的电脑上刚设置了密钥）
    void refresh(QObject* context, Done done);

    // ---- 密钥 ----
    // 生成一把新密钥，返回给用户看的写法（只显示这一次）。用户确认保存好以后调 commit_new_key
    [[nodiscard]] QString generate_key();
    void commit_new_key(QObject* context, Done done);
    // 输入已有的密钥（换了电脑）：和账号的校验值核对无误就存在这台电脑上。返回错误原因，空表示成功
    [[nodiscard]] QString enter_key(const QString& text);

    // ---- 加密文件 ----
    // 打开加密文件：读文件头 → 联网要服务端密钥（顺便查权限、有效期）→ 解开文件钥匙
    using UnlockCallback = std::function<void(const std::expected<UnlockedFile, UnlockError>& result)>;
    void unlock(const QString& path, QObject* context, UnlockCallback callback);
    // 加密前在服务器上登记：拿到文件编号，生成文件钥匙并包好。文件内容由调用方在后台线程里加密
    void register_file(const QString& name, qint64 size, QObject* context, Then<NewVaultFile> done);
    // 记下加密文件在这台电脑上的位置（"我的加密文件"里双击能直接打开）
    void remember_path(const QString& file_id, const QString& path);
    void list_files(QObject* context, Then<QList<VaultFile>> done);
    // 作废：服务器删掉这个文件的盐，谁都再也打不开（包括自己），分享也一起失效
    void revoke_file(const QString& file_id, QObject* context, Done done);

    // ---- 分享 ----
    // days：1、7、30，0 表示永久
    void create_share(const QString& file_id, const QString& name, int days, QObject* context, Then<NewShare> done);
    void list_shares(const QString& file_id, QObject* context, Then<QList<VaultShare>> done);
    void cancel_share(const QString& share_id, QObject* context, Done done);
    // 领取分享：text 是用户粘贴的链接（可以带着提取码），code 为空时用 text 里找到的提取码
    void accept_share(const QString& text, const QString& code, QObject* context, Then<AcceptedShare> done);
    void list_received(QObject* context, Then<QList<ReceivedShare>> done);

    // ---- 跟着账号同步的数据（视频源列表、观看记录）----
    // 内容在这台电脑上压缩、用用户密钥加密后才上传，服务器只存密文。所以要登录、而且这台电脑上有密钥才能同步
    [[nodiscard]] bool can_sync() const noexcept { return logged_in() && has_key_; }
    // 服务器上的一份：rev 是版本号（从没写过为 0），data 是解密后的内容（从没写过为空）
    struct SyncBlob {
        qint64 rev = 0;
        QByteArray data;
    };
    // kind："sources" / "lives" / "history"。服务器还不认识这一种（旧版服务器没有 lives）时，错误文字是 kSyncUnsupported
    void sync_pull(const QString& kind, QObject* context, Then<SyncBlob> done);
    // 写一份，成功时返回新的版本号。base_rev 是拉下来时的版本号：别的电脑先写过时失败，错误文字是 kSyncConflict，
    // 这时要重新拉下来合并再写
    void sync_push(const QString& kind, qint64 base_rev, const QByteArray& data, QObject* context, Then<qint64> done);
    static inline const QString kSyncConflict = QStringLiteral("sync_conflict");
    static inline const QString kSyncUnsupported = QStringLiteral("sync_unsupported");

signals:
    // 登录、退出、密钥变了：菜单和窗口据此刷新
    void account_changed();

private:
    // 带登录令牌发请求。服务器说登录失效（401）时顺便退出登录，界面会提示重新登录
    void call(const QByteArray& method, const QString& path, const QJsonObject& body, QObject* context,
              VaultCallback callback);
    void apply_login(const QJsonObject& result);
    void load_account();
    void store_user_key(const crypto::Key256& key);
    // 用到用户密钥时才从本机 DPAPI 保存的地方解出来（并核对校验值），调用方用完马上清零：
    // 密钥不在内存里常驻，程序开着但没在加密、打开文件的时候，内存里没有它
    [[nodiscard]] std::optional<crypto::Key256> load_user_key() const;
    void open_shared(const std::shared_ptr<crypto::StpencReader>& reader, const QStringList& share_ids,
                     QObject* context, UnlockCallback callback);
    void open_owned(const std::shared_ptr<crypto::StpencReader>& reader, QObject* context, UnlockCallback callback);
    [[nodiscard]] QString account_group() const;

    VaultClient client_;
    QString email_;
    QString key_check_;                      // 服务器上这个账号的密钥校验值；没设置过为空
    bool has_key_ = false;  // 这台电脑上保存着和 key_check_ 对得上的密钥（密钥本身用到时才解，见 load_user_key）
    std::optional<crypto::Key256> pending_key_;  // 刚生成、还没确认的新密钥
};

}  // namespace mp::ui

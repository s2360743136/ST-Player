#include "single_instance.h"

#include <QByteArray>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QIODevice>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaObject>
#include <QStandardPaths>
#include <QThread>

#include <csignal>
#include <sys/file.h>
#include <unistd.h>

#include "core/log.h"

namespace mp::ui {

namespace {

QString server_name() {
    // 区分当前登录用户，避免多用户会话相互冲突
    return QStringLiteral("st-player-single-instance-%1").arg(static_cast<qulonglong>(::getuid()));
}

QString pid_file_path() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    return QDir(dir).filePath(server_name() + QStringLiteral(".pid"));
}

QByteArray encode(const QStringList& arguments) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << arguments;
    return data;
}

QStringList decode(const QByteArray& data) {
    QDataStream stream(data);
    stream.setVersion(QDataStream::Qt_6_0);
    QStringList arguments;
    stream >> arguments;
    return stream.status() == QDataStream::Ok ? arguments : QStringList();
}

unsigned long read_owner_pid() {
    QFile file(pid_file_path());
    if (!file.open(QIODevice::ReadOnly)) {
        return 0;
    }
    return file.readAll().trimmed().toULong();
}

}  // namespace

SingleInstance::SingleInstance(QObject* parent) : QObject(parent) {}

SingleInstance::~SingleInstance() {
    if (window_ != nullptr) {
        auto* server = static_cast<QLocalServer*>(window_);
        server->close();
        delete server;
        window_ = nullptr;
        QFile::remove(pid_file_path());
    }
    if (mutex_ != nullptr) {
        const int fd = static_cast<int>(reinterpret_cast<intptr_t>(mutex_)) - 1;
        if (fd >= 0) {
            ::flock(fd, LOCK_UN);
            ::close(fd);
        }
        mutex_ = nullptr;
    }
}

bool SingleInstance::running() {
    QLocalSocket probe;
    probe.connectToServer(server_name());
    if (probe.waitForConnected(250)) {
        probe.disconnectFromServer();
        return true;
    }
    return false;
}

bool SingleInstance::acquire() {
    const QString lock_path = pid_file_path() + QStringLiteral(".lock");
    const QByteArray lock_utf8 = lock_path.toUtf8();
    const int fd = ::open(lock_utf8.constData(), O_CREAT | O_RDWR, 0600);
    if (fd >= 0) {
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            return false;
        }
        mutex_ = reinterpret_cast<void*>(static_cast<intptr_t>(fd) + 1);
    }

    // 清理上次异常退出遗留的死 socket
    QLocalServer::removeServer(server_name());
    auto* server = new QLocalServer(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server->listen(server_name())) {
        log_warn("监听单实例本地套接字失败：{}", server->errorString().toStdString());
        delete server;
        return true;
    }
    window_ = server;

    QFile pid_file(pid_file_path());
    if (pid_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        pid_file.write(QByteArray::number(static_cast<qulonglong>(::getpid())));
    }

    connect(server, &QLocalServer::newConnection, this, [this, server] {
        while (QLocalSocket* client = server->nextPendingConnection()) {
            connect(client, &QLocalSocket::readyRead, this, [this, client] {
                if (client->bytesAvailable() < 4) {
                    return;
                }
                const QByteArray payload = client->readAll();
                if (!payload.isEmpty()) {
                    deliver(decode(payload));
                    client->write("OK");
                    client->flush();
                    client->disconnectFromServer();
                }
            });
            connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
        }
    });
    return true;
}

bool SingleInstance::forward(const QStringList& arguments) {
    QLocalSocket socket;
    for (int i = 0; i < 30; ++i) {
        socket.connectToServer(server_name());
        if (socket.waitForConnected(200)) {
            break;
        }
        QThread::msleep(100);
    }
    if (socket.state() != QLocalSocket::ConnectedState) {
        return false;
    }
    owner_process_ = read_owner_pid();
    const QByteArray payload = encode(arguments);
    socket.write(payload);
    if (!socket.waitForBytesWritten(3000)) {
        return false;
    }
    socket.waitForReadyRead(3000);
    socket.disconnectFromServer();
    return true;
}

bool SingleInstance::wait_for_exit(int timeout_ms) {
    if (owner_process_ == 0) {
        return true;
    }
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout_ms) {
        if (::kill(static_cast<pid_t>(owner_process_), 0) != 0) {
            return true;
        }
        QThread::msleep(50);
    }
    return ::kill(static_cast<pid_t>(owner_process_), 0) != 0;
}

void SingleInstance::deliver(const QStringList& arguments) {
    QMetaObject::invokeMethod(
        this, [this, arguments] { emit arguments_received(arguments); }, Qt::QueuedConnection);
}

}  // namespace mp::ui

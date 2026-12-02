#include <QApplication>
#include <QByteArray>
#include <QCommandLineParser>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QSerialPort>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#ifdef DISKPULSE_POC_HAS_WEBSOCKETS
#include <QWebSocket>
#endif

namespace {
void reportSerialFrame(const QByteArray &received, qint64 totalBytes)
{
    qInfo().noquote() << QStringLiteral("SERIAL received_total=%1").arg(totalBytes);
    qInfo().noquote() << QStringLiteral("SERIAL first64_hex=%1")
                             .arg(QString::fromLatin1(received.left(64).toHex(' ')));

    if (received.size() < 4) {
        qInfo("SERIAL parse=incomplete_length_header");
        return;
    }

    const auto *bytes = reinterpret_cast<const uchar *>(received.constData());
    const quint32 length = (quint32(bytes[0]) << 24) | (quint32(bytes[1]) << 16)
        | (quint32(bytes[2]) << 8) | quint32(bytes[3]);
    qInfo().noquote() << QStringLiteral("SERIAL frame_length=%1").arg(length);

    if (length == 0 || length > (1U << 20)) {
        qInfo().noquote() << QStringLiteral("SERIAL parse=length_invalid valid=1..1048576 actual=%1")
                                 .arg(length);
        return;
    }
    if (received.size() < int(4 + length)) {
        qInfo().noquote() << QStringLiteral("SERIAL parse=incomplete_payload expected=%1 buffered=%2")
                                 .arg(4 + length)
                                 .arg(received.size());
        return;
    }

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(received.mid(4, length), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        qInfo().noquote() << QStringLiteral("SERIAL parse=json_invalid error=%1").arg(error.errorString());
        return;
    }
    qInfo().noquote() << QStringLiteral("SERIAL parse=json_success payload=%1")
                             .arg(QString::fromUtf8(document.toJson(QJsonDocument::Compact)));
}

int runSerial(QApplication &app)
{
    QSerialPort serial;
    serial.setPortName(QStringLiteral("COM3"));
    serial.setBaudRate(QSerialPort::Baud115200);
    serial.setDataBits(QSerialPort::Data8);
    serial.setParity(QSerialPort::NoParity);
    serial.setStopBits(QSerialPort::OneStop);
    serial.setFlowControl(QSerialPort::NoFlowControl);

    const bool opened = serial.open(QIODevice::ReadWrite);
    qInfo().noquote() << QStringLiteral("SERIAL open=%1 port=COM3 baud=115200")
                             .arg(opened ? QStringLiteral("true") : QStringLiteral("false"));
    qInfo().noquote() << QStringLiteral("SERIAL errorString=%1").arg(serial.errorString());
    if (!opened) {
        return 4;
    }

    QByteArray received;
    qint64 totalBytes = 0;
    QObject::connect(&serial, &QSerialPort::readyRead, &serial, [&]() mutable {
        const QByteArray chunk = serial.readAll();
        totalBytes += chunk.size();
        constexpr int maxBuffered = (1 << 20) + 4;
        if (received.size() < maxBuffered) {
            received.append(chunk.left(maxBuffered - received.size()));
        }
    });
    QObject::connect(&serial, &QSerialPort::errorOccurred, &serial,
        [&](QSerialPort::SerialPortError error) {
            qInfo().noquote() << QStringLiteral("SERIAL error=%1 errorString=%2")
                                     .arg(int(error))
                                     .arg(serial.errorString());
        });

    const QJsonObject hello{
        {QStringLiteral("type"), QStringLiteral("hello")},
        {QStringLiteral("board"), QStringLiteral("qt-poc")},
        {QStringLiteral("fw_version"), QStringLiteral("0.9.3-poc")},
    };
    const QByteArray payload = QJsonDocument(hello).toJson(QJsonDocument::Compact);
    const quint32 length = quint32(payload.size());
    QByteArray frame;
    frame.append(char((length >> 24) & 0xff));
    frame.append(char((length >> 16) & 0xff));
    frame.append(char((length >> 8) & 0xff));
    frame.append(char(length & 0xff));
    frame.append(payload);

    qInfo().noquote() << QStringLiteral("SERIAL hello_payload=%1").arg(QString::fromUtf8(payload));
    qInfo().noquote() << QStringLiteral("SERIAL hello_frame_hex=%1")
                             .arg(QString::fromLatin1(frame.toHex(' ')));
    const qint64 written = serial.write(frame);
    serial.flush();
    qInfo().noquote() << QStringLiteral("SERIAL hello_written=%1 frame_size=%2 errorString=%3")
                             .arg(written)
                             .arg(frame.size())
                             .arg(serial.errorString());

    QTimer::singleShot(8000, &serial, [&]() mutable {
        reportSerialFrame(received, totalBytes);
        serial.close();
        qInfo("SERIAL closed=true");
        app.quit();
    });
    return app.exec();
}

int runRawHttp()
{
    QTcpSocket socket;
    socket.connectToHost(QStringLiteral("127.0.0.1"), 19742);
    if (!socket.waitForConnected(3000)) {
        qInfo().noquote() << QStringLiteral("RAWHTTP connected=false error=%1(%2)")
                                 .arg(int(socket.error()))
                                 .arg(socket.errorString());
        return 12;
    }
    const QByteArray request = QByteArray("GET /api/health HTTP/1.1\r\n")
        + "Host: 127.0.0.1:19742\r\nConnection: close\r\n\r\n";
    socket.write(request);
    if (!socket.waitForBytesWritten(3000)) {
        qInfo().noquote() << QStringLiteral("RAWHTTP write_error=%1(%2)")
                                 .arg(int(socket.error()))
                                 .arg(socket.errorString());
        return 13;
    }

    qInfo("RAWHTTP connected=true request_written=true");
    QByteArray response;
    while (socket.state() != QAbstractSocket::UnconnectedState) {
        if (!socket.waitForReadyRead(5000)) {
            qInfo().noquote() << QStringLiteral("RAWHTTP read_error=%1(%2)")
                                     .arg(int(socket.error()))
                                     .arg(socket.errorString());
            break;
        }
        response += socket.readAll();
    }
    response += socket.readAll();
    qInfo().noquote() << QStringLiteral("RAWHTTP bytes=%1").arg(response.size());
    qInfo().noquote() << QStringLiteral("RAWHTTP response=%1").arg(QString::fromUtf8(response));
    return response.contains("HTTP/1.1 200 OK") && response.contains("diskpulse-web") ? 0 : 14;
}

struct HttpResult {
    int status = 0;
    QByteArray body;
};

HttpResult performHttpRequest(const QString &name, const QString &method,
    const QString &path, const QByteArray &payload = QByteArray(),
    const QByteArray &sessionToken = QByteArray())
{
    auto *manager = new QNetworkAccessManager();
    QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:19742") + path));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setRawHeader("Connection", "close");
    if (!sessionToken.isEmpty()) {
        request.setRawHeader("X-DiskPulse-Session", sessionToken);
    }
    QNetworkReply *reply = method == QStringLiteral("GET")
        ? manager->get(request)
        : manager->post(request, payload);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
    timeout.start(5000);
    loop.exec();

    HttpResult result;
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.body = reply->readAll();
    const int error = int(reply->error());
    const QString errorString = reply->errorString();
    qInfo().noquote() << QStringLiteral("HTTP %1 error=%2(%3) status=%4")
                             .arg(name)
                             .arg(error)
                             .arg(errorString)
                             .arg(result.status);
    qInfo().noquote() << QStringLiteral("HTTP %1 body=%2")
                             .arg(name, QString::fromUtf8(result.body));
    delete reply;
    delete manager;
    return result;
}

void pauseBetweenHttpRequests()
{
    QEventLoop loop;
    QTimer::singleShot(300, &loop, &QEventLoop::quit);
    loop.exec();
}

QByteArray generateDesktopSecret()
{
    const quint64 first = QRandomGenerator::system()->generate64();
    const quint64 second = QRandomGenerator::system()->generate64();
    QByteArray random;
    random.append(reinterpret_cast<const char *>(&first), sizeof(first));
    random.append(reinterpret_cast<const char *>(&second), sizeof(second));
    return random.toHex();
}

int runHttp(QApplication &app, const QString &grabPath)
{
    QWidget window;
    window.setWindowTitle(QStringLiteral("DiskPulse Qt HTTP PoC"));
    window.resize(700, 180);
    auto *layout = new QVBoxLayout(&window);
    auto *label = new QLabel(QStringLiteral("Waiting for localhost HTTP responses..."), &window);
    layout->addWidget(label);
    window.show();

    const QByteArray desktopSecret = generateDesktopSecret();
    const QString root = QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/../.."));
    const QString logPath = root + QStringLiteral("/qt-poc/build/webd-desktop.log");
    QProcess webd;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("DISKPULSE_DESKTOP_SECRET"), QString::fromLatin1(desktopSecret));
    webd.setProcessEnvironment(environment);
    webd.setWorkingDirectory(root);
    webd.setProgram(root + QStringLiteral("/src-tauri/target/release/diskpulse-webd.exe"));
    webd.setArguments({QStringLiteral("19742")});
    webd.setStandardOutputFile(logPath);
    webd.setStandardErrorFile(root + QStringLiteral("/qt-poc/build/webd-desktop-error.log"));
    webd.start();
    if (!webd.waitForStarted(3000)) {
        label->setText(QStringLiteral("Failed to start diskpulse-webd"));
        return 15;
    }
    pauseBetweenHttpRequests();

    const HttpResult health = performHttpRequest(QStringLiteral("health"),
        QStringLiteral("GET"), QStringLiteral("/api/health"));
    pauseBetweenHttpRequests();
    const HttpResult list = performHttpRequest(QStringLiteral("list_drives"),
        QStringLiteral("POST"), QStringLiteral("/api/cmd/list_drives"), QByteArray("{}"));

    const QJsonObject listObject = QJsonDocument::fromJson(list.body).object();
    const QJsonArray drives = listObject.value(QStringLiteral("payload")).toArray();
    const QString firstDrive = drives.isEmpty() ? QString() : drives.first().toString();

    const bool hasFirstDrive = !firstDrive.isEmpty();
    QString storagePath = firstDrive;
    if (storagePath.size() == 1 && storagePath.at(0).isLetter()) {
        storagePath = QStringLiteral("%1:\\").arg(storagePath);
    } else if (storagePath.endsWith(QLatin1Char(':'))) {
        storagePath += QLatin1Char('\\');
    }
    const QString storageCommand = hasFirstDrive ? QStringLiteral("get_storage_info")
                                                 : QStringLiteral("get_system_info");
    const QJsonObject storageRequest = hasFirstDrive
        ? QJsonObject{{QStringLiteral("path"), storagePath}}
        : QJsonObject{};
    pauseBetweenHttpRequests();
    const HttpResult storage = performHttpRequest(storageCommand,
        QStringLiteral("POST"), QStringLiteral("/api/cmd/") + storageCommand,
        QJsonDocument(storageRequest).toJson(QJsonDocument::Compact));
    pauseBetweenHttpRequests();
    const HttpResult clean = performHttpRequest(QStringLiteral("desktop_clean_items"),
        QStringLiteral("POST"), QStringLiteral("/desktop/cmd/clean_items"),
        QByteArray("{\"items\":[]}"), desktopSecret);
    pauseBetweenHttpRequests();
    const HttpResult browserClean = performHttpRequest(QStringLiteral("browser_clean_items"),
        QStringLiteral("POST"), QStringLiteral("/api/cmd/clean_items"),
        QByteArray("{\"items\":[]}"), desktopSecret);

    const QJsonObject storageObject = QJsonDocument::fromJson(storage.body).object()
        .value(QStringLiteral("payload")).toObject();
    const QJsonValue totalValue = storageObject.value(QStringLiteral("total_bytes"));
    const QJsonValue freeValue = storageObject.value(QStringLiteral("free_bytes"));
    const bool hasTotal = totalValue.isDouble();
    const bool hasFree = freeValue.isDouble();
    const quint64 totalBytes = hasTotal ? quint64(totalValue.toDouble()) : 0;
    const quint64 freeBytes = hasFree ? quint64(freeValue.toDouble()) : 0;

    bool passed = health.status == 200 && list.status == 200
        && listObject.value(QStringLiteral("ok")).toBool() && hasFirstDrive
        && storage.status == 200 && hasTotal && hasFree;
    const QJsonObject cleanObject = QJsonDocument::fromJson(clean.body).object();
    passed = passed && clean.status == 200 && cleanObject.value(QStringLiteral("ok")).toBool();
    const QJsonObject browserCleanObject = QJsonDocument::fromJson(browserClean.body).object();
    const QString browserCleanError = browserCleanObject.value(QStringLiteral("error")).toString();
    passed = passed && browserClean.status == 403
        && !browserCleanObject.value(QStringLiteral("ok")).toBool()
        && browserCleanError.contains(QStringLiteral("requires desktop confirmation"));

    webd.kill();
    webd.waitForFinished(3000);
    QFile logFile(logPath);
    const bool logOpened = logFile.open(QIODevice::ReadOnly);
    const QByteArray logBytes = logOpened ? logFile.readAll() : QByteArray();
    const bool secretLogged = logBytes.contains(desktopSecret);
    const bool environmentClearLogged = logBytes.contains("desktop_secret_env_present=false");
    qInfo().noquote() << QStringLiteral("DESKTOP secret_log_match=%1 environment_clear_logged=%2")
                             .arg(secretLogged ? QStringLiteral("true") : QStringLiteral("false"))
                             .arg(environmentClearLogged ? QStringLiteral("true") : QStringLiteral("false"));
    passed = passed && logOpened && !secretLogged && environmentClearLogged;

    if (hasFirstDrive) {
        QString text = QStringLiteral("Drive count: %1\nFirst drive: %2")
                           .arg(drives.size())
                           .arg(firstDrive);
        if (hasTotal && hasFree) {
            const double totalGiB = double(totalBytes) / 1073741824.0;
            const double freeGiB = double(freeBytes) / 1073741824.0;
            text += QStringLiteral("\nTotal: %1 bytes (%2 GiB)\nFree: %3 bytes (%4 GiB)")
                        .arg(totalBytes)
                        .arg(QString::number(totalGiB, 'f', 2))
                        .arg(freeBytes)
                        .arg(QString::number(freeGiB, 'f', 2));
        } else {
            text += QStringLiteral("\nCapacity: unavailable");
        }
        label->setText(text);
        qInfo().noquote() << QStringLiteral("UI drive_count=%1 first_drive=%2 total_bytes=%3 free_bytes=%4")
                                 .arg(drives.size())
                                 .arg(firstDrive)
                                 .arg(totalBytes)
                                 .arg(freeBytes);
    } else {
        label->setText(QStringLiteral("No drive data returned"));
    }

    if (!grabPath.isEmpty()) {
        app.processEvents();
        const bool saved = window.grab().save(grabPath);
        qInfo().noquote() << QStringLiteral("WINDOW http_grab=%1 path=%2")
                                 .arg(saved ? QStringLiteral("true") : QStringLiteral("false"))
                                 .arg(grabPath);
        return passed && saved ? 0 : 8;
    }

    const int exitCode = app.exec();
    return exitCode == 0 && !passed ? 11 : exitCode;
}

#ifdef DISKPULSE_POC_HAS_WEBSOCKETS
int runWebSocket(QApplication &app)
{
    QWebSocket socket;
    bool connected = false;
    bool receivedFrame = false;

    QObject::connect(&socket, &QWebSocket::connected, &socket, [&]() {
        connected = true;
        qInfo("WEBSOCKET connected url=ws://127.0.0.1:19741");
        const QString ping = QStringLiteral(R"({"type":"ping","payload":{"id":"qt-poc-1"}})");
        socket.sendTextMessage(ping);
        qInfo().noquote() << QStringLiteral("WEBSOCKET sent=%1").arg(ping);
    });
    QObject::connect(&socket, &QWebSocket::disconnected, &socket, [&]() {
        qInfo().noquote() << QStringLiteral("WEBSOCKET disconnected errorString=%1").arg(socket.errorString());
        app.quit();
    });
    QObject::connect(&socket, &QWebSocket::errorOccurred, &socket,
        [&](QAbstractSocket::SocketError error) {
            qInfo().noquote() << QStringLiteral("WEBSOCKET error=%1 errorString=%2")
                                     .arg(int(error))
                                     .arg(socket.errorString());
        });
    QObject::connect(&socket, &QWebSocket::textMessageReceived, &socket, [&](const QString &message) {
        receivedFrame = true;
        qInfo().noquote() << QStringLiteral("WEBSOCKET received_text=%1").arg(message);
        QTimer::singleShot(250, &socket, &QWebSocket::close);
    });
    QObject::connect(&socket, &QWebSocket::binaryMessageReceived, &socket, [&](const QByteArray &message) {
        receivedFrame = true;
        qInfo().noquote() << QStringLiteral("WEBSOCKET received_binary_hex=%1")
                                 .arg(QString::fromLatin1(message.toHex(' ')));
    });

    QTimer::singleShot(5000, &socket, [&]() {
        if (connected) {
            qInfo().noquote() << QStringLiteral("WEBSOCKET receive_timeout=5000ms receivedFrame=%1")
                                     .arg(receivedFrame ? QStringLiteral("true") : QStringLiteral("false"));
            socket.close();
        }
    });
    QTimer::singleShot(10000, &socket, [&]() {
        if (!connected) {
            qInfo().noquote() << QStringLiteral("WEBSOCKET connect_timeout=10000ms errorString=%1")
                                     .arg(socket.errorString());
            app.exit(7);
        }
    });

    socket.open(QUrl(QStringLiteral("ws://127.0.0.1:19741")));
    return app.exec();
}
#else
int runWebSocket(QApplication &)
{
    qWarning("WEBSOCKET available=false reason=Qt6WebSockets_DIR_not_found");
    return 7;
}
#endif
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption serialOption(QStringLiteral("serial"), QStringLiteral("Run the COM3 serial probe."));
    QCommandLineOption webSocketOption(QStringLiteral("websocket"), QStringLiteral("Run the Rust relay probe."));
    QCommandLineOption httpOption(QStringLiteral("http"), QStringLiteral("Run the Rust HTTP command probe."));
    QCommandLineOption rawHttpOption(QStringLiteral("raw-http"), QStringLiteral("Run the raw QTcpSocket health probe."));
    QCommandLineOption grabOption(QStringLiteral("grab"), QStringLiteral("Save the window and exit."), QStringLiteral("path"));
    parser.addOption(serialOption);
    parser.addOption(webSocketOption);
    parser.addOption(httpOption);
    parser.addOption(rawHttpOption);
    parser.addOption(grabOption);
    parser.process(app);

    if (parser.isSet(serialOption)) {
        return runSerial(app);
    }
    if (parser.isSet(webSocketOption)) {
        return runWebSocket(app);
    }
    if (parser.isSet(httpOption)) {
        return runHttp(app, parser.value(grabOption));
    }
    if (parser.isSet(rawHttpOption)) {
        return runRawHttp();
    }

    QWidget window;
    window.setWindowTitle(QStringLiteral("DiskPulse Qt PoC"));
    window.resize(480, 320);
    window.show();
    qInfo("WINDOW shown title=DiskPulse Qt PoC");

    if (parser.isSet(grabOption)) {
        const QString path = parser.value(grabOption);
        QTimer::singleShot(1000, &window, [&]() {
            const bool saved = window.grab().save(path);
            qInfo().noquote() << QStringLiteral("WINDOW grab=%1 path=%2")
                                     .arg(saved ? QStringLiteral("true") : QStringLiteral("false"))
                                     .arg(path);
            app.exit(saved ? 0 : 8);
        });
    }
    return app.exec();
}

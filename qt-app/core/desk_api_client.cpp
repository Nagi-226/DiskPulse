#include "desk_api_client.h"

DeskApiClient::DeskApiClient(QObject *parent)
    : QObject(parent)
{
}

void DeskApiClient::setSessionToken(const QByteArray &token)
{
    m_token = token;
}

QNetworkReply *DeskApiClient::command(const QString &name, const QJsonObject &payload, int timeoutMs)
{
    return send("POST", "/desktop/cmd/" + name, QJsonDocument(payload), timeoutMs);
}

QNetworkReply *DeskApiClient::events(quint64 since)
{
    return send("GET", "/desktop/events?since=" + QString::number(since), QJsonDocument(), 5000);
}

QNetworkReply *DeskApiClient::health()
{
    return send("GET", "/api/health", QJsonDocument(), 1500);
}

QNetworkReply *DeskApiClient::cancelScan()
{
    return command("cancel_scan", {}, 5000);
}

QNetworkReply *DeskApiClient::send(const QString &method, const QString &path,
    const QJsonDocument &body, int timeoutMs)
{
    QNetworkRequest request(
        QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(m_port).arg(path)));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Connection", "close");
    if (!m_token.isEmpty()) {
        request.setRawHeader("X-DiskPulse-Session", m_token);
    }
    QNetworkReply *reply = method == "GET" ? m_manager.get(request)
                                           : m_manager.post(request, body.toJson(QJsonDocument::Compact));
    QTimer::singleShot(timeoutMs, reply, [reply] {
        if (reply->isRunning()) {
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { finish(reply); });
    return reply;
}

void DeskApiClient::finish(QNetworkReply *reply)
{
    Result result;
    const QByteArray bytes = reply->readAll();
    const QJsonParseError parseError = QJsonParseError();
    Q_UNUSED(parseError)
    const QJsonDocument document = QJsonDocument::fromJson(bytes);
    if (document.isObject()) {
        result.envelope = document.object();
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError && result.envelope.isEmpty()) {
        result.error = QString("network(%1): %2").arg(int(reply->error())).arg(reply->errorString());
    }
    if (!result.envelope.value("ok").toBool()) {
        result.error = result.envelope.value("error").toString(result.error);
        result.authFailure = status == 403 && result.error == "desktop channel disabled";
    }
    // 取消判定必须是"包含"而不是"等于"：四个扫描各有各的文案
    //   "Scan cancelled" / "Large file scan cancelled" / "Duplicate scan cancelled" /
    //   "Aging scan cancelled" / "Fragmentation scan cancelled"
    // 原来写死 result.error == "Scan cancelled"，其余三四个永远匹配不上，
    // 于是取消之后 UI 走的是"失败"分支。
    result.cancelled = result.error.contains(QLatin1String("cancelled"), Qt::CaseInsensitive);
    emit finished(reply, result);
    reply->deleteLater();
}

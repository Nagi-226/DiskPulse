#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

class DeskApiClient : public QObject
{
    Q_OBJECT
public:
    struct Result {
        QJsonObject envelope;
        QString error;
        bool cancelled = false;
        bool authFailure = false;
    };

    explicit DeskApiClient(QObject *parent = nullptr);
    void setSessionToken(const QByteArray &token);
    /// @brief 设置 webd 端口。必须与 SidecarManager::port() 一致，
    ///        否则请求会打到别的实例（或僵尸）的 sidecar 上。
    void setPort(quint16 port) { m_port = port; }
    QNetworkReply *command(const QString &name, const QJsonObject &payload = {}, int timeoutMs = 10000);
    QNetworkReply *events(quint64 since);
    QNetworkReply *health();
    QNetworkReply *cancelScan();

signals:
    void finished(QNetworkReply *reply, const DeskApiClient::Result &result);

private:
    QNetworkReply *send(const QString &method, const QString &path, const QJsonDocument &body, int timeoutMs);
    void finish(QNetworkReply *reply);

    QNetworkAccessManager m_manager;
    QByteArray m_token;
    quint16 m_port = 19742;
};

#include "event_poller.h"
#include <QJsonArray>

EventPoller::EventPoller(DeskApiClient *client, QObject *parent)
    : QObject(parent), m_client(client)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &EventPoller::poll);
}

quint64 EventPoller::since() const
{
    return m_since;
}

void EventPoller::setBusy(bool busy)
{
    m_busy = busy;
    m_interval = busy ? 250 : 1000;
    if (m_running && !m_inFlight) {
        m_timer.start(m_interval);
    }
}

void EventPoller::resetCursor()
{
    m_since = 0;
    m_emptyCount = 0;
    ++m_cursorGeneration;   // 让还在飞的旧回包作废
}

void EventPoller::start()
{
    if (m_running) {
        return;
    }
    m_running = true;
    poll();
}

void EventPoller::stop()
{
    m_running = false;
    m_timer.stop();
}

void EventPoller::poll()
{
    if (!m_running || m_inFlight) {
        return;
    }
    m_inFlight = true;
    const int generation = m_cursorGeneration;
    QNetworkReply *reply = m_client->events(m_since);
    connect(m_client, &DeskApiClient::finished, this,
        [this, reply, generation](QNetworkReply *finishedReply, const DeskApiClient::Result &result) {
            if (finishedReply != reply) {
                return;
            }
            m_inFlight = false;
            if (generation != m_cursorGeneration) {
                // 这条回包属于旧 sidecar 的序号空间：既不能发事件，也不能回写 m_since
                if (m_running) {
                    m_timer.start(0);
                }
                return;
            }
            if (!result.error.isEmpty() && !result.envelope.value("ok").toBool()) {
                emit pollError(result.error);
            } else {
                const auto payload = result.envelope.value("payload").toObject();
                const auto events = payload.value("events").toArray();
                if (events.isEmpty()) {
                    m_emptyCount += 1;
                } else {
                    m_emptyCount = 0;
                    for (const auto &value : events) {
                        const auto event = value.toObject();
                        const quint64 seq = quint64(event.value("seq").toDouble());
                        if (seq > m_since + 1) {
                            emit gapDetected(m_since + 1, seq);
                        }
                        emit eventReceived(event.value("kind").toString(), event.value("data").toObject());
                        m_since = seq;
                    }
                }
                const quint64 next = quint64(payload.value("next").toDouble());
                m_since = qMax(m_since, next);
            }
            if (m_running) {
                const int backoff = !m_busy && m_emptyCount >= 5 ? 2000 : m_interval;
                m_timer.start(backoff);
            }
        });
}

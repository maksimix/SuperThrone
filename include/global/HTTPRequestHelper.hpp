#pragma once

#include <QObject>
#include <functional>

namespace Configs_network {
    struct HTTPResponse {
        QString error;
        QByteArray data;
        QList<QPair<QByteArray, QByteArray>> header;
    };

    struct DownloadProgressReport
    {
        QString fileName;
        qint64 downloadedSize;
        qint64 totalSize;
    };

    class NetworkRequestHelper : QObject {
        Q_OBJECT

        explicit NetworkRequestHelper(QObject *parent) : QObject(parent){};

        ~NetworkRequestHelper() override = default;
        ;

    public:
        static HTTPResponse HttpGet(const QString &url, bool sendHwid = false, bool useProxy = false);

        static QString GetHeader(const QList<QPair<QByteArray, QByteArray>> &header, const QString &name);

        static QString DownloadAsset(const QString &url, const QString &fileName);

        // Probe that deliberately bypasses every proxy setting. Used to tell "this server is
        // dead" apart from "the machine has no internet at all" — without it a network outage
        // looks exactly like every server failing at once.
        static bool ProbeDirect(const QString &url, int timeoutMs = 4000);

        // Probe through the local mixed inbound, i.e. the exact path a browser configured by
        // the system proxy takes. Confirms the whole chain (inbound -> core -> server), which
        // the core's own test RPC does not.
        static bool ProbeThroughInbound(const QString &url, int timeoutMs = 5000);

        // Reads back what the OS actually tells applications to use, and reports whether that
        // is our own inbound. The registry is shared with the whole system, so "we set it
        // once" is not evidence that it is still set: this is the only way to notice that
        // another VPN client, a GPO or the Settings app pointed traffic away from the tunnel.
        // outDescription receives a human-readable form of what was found instead.
        static bool SystemProxyPointsAtInbound(QString *outDescription = nullptr);
    };
} // namespace Configs_network

using namespace Configs_network;

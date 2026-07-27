#include "include/global/HTTPRequestHelper.hpp"

#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QFile>
#include <QApplication>
#include <QMap>
#include <QStringList>



#include "include/global/Configs.hpp"
#include "include/ui/mainwindow.h"
#include "include/global/DeviceDetailsHelper.hpp"

namespace Configs_network {

    namespace {
        // Decides how an app request (subscriptions, route profiles, update feed) is sent.
        enum class ProxyDecision { Direct, ThroughProxy, Refuse };

        // There is nothing to proxy through until a profile is running, so a request can
        // only wait or go direct. Refusing is right when the user explicitly asked for a
        // proxied request (net_use_proxy / useProxy) and would consider a direct one a
        // leak. But spmode_system_proxy alone is just "arm the OS proxy once connected":
        // with no profile running no OS proxy is even set, and refusing there deadlocks
        // startup: the route profile and subscriptions we need in order to connect are
        // themselves fetched over HTTP.
        ProxyDecision decideProxy(bool useProxy) {
            const auto* settings = Configs::dataManager->settingsRepo.get();
            const bool explicitProxy = settings->net_use_proxy || useProxy;
            const bool running = settings->started_id >= 0;

            if (explicitProxy) return running ? ProxyDecision::ThroughProxy : ProxyDecision::Refuse;
            if (settings->spmode_system_proxy) return running ? ProxyDecision::ThroughProxy : ProxyDecision::Direct;
            return ProxyDecision::Direct;
        }
    }

    HTTPResponse NetworkRequestHelper::HttpGet(const QString &url, bool sendHwid, bool useProxy) {
        QNetworkRequest request;
        QNetworkAccessManager accessManager;
        accessManager.setTransferTimeout(10000);
        request.setUrl(url);
        const auto proxyDecision = decideProxy(useProxy);
        if (proxyDecision == ProxyDecision::Refuse) {
            return HTTPResponse{QObject::tr("Request with proxy but no profile started.")};
        }
        if (proxyDecision == ProxyDecision::ThroughProxy) {
            QNetworkProxy p;
            p.setType(QNetworkProxy::HttpProxy);
            p.setHostName(Configs::dataManager->settingsRepo->inbound_address == "::" ? "127.0.0.1" : Configs::dataManager->settingsRepo->inbound_address);
            p.setPort(Configs::dataManager->settingsRepo->inbound_socks_port);
            if (Configs::dataManager->settingsRepo->inbound_auth) {
                p.setUser(Configs::dataManager->settingsRepo->inbound_user);
                p.setPassword(Configs::dataManager->settingsRepo->inbound_pass);
            }
            accessManager.setProxy(p);
        }
        // Set attribute
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setHeader(QNetworkRequest::KnownHeaders::UserAgentHeader, Configs::dataManager->settingsRepo->GetUserAgent());
        if (Configs::dataManager->settingsRepo->net_insecure) {
            QSslConfiguration c;
            c.setPeerVerifyMode(QSslSocket::PeerVerifyMode::VerifyNone);
            request.setSslConfiguration(c);
        }
        //Attach HWID and device info headers if enabled in settings
        if (sendHwid) {
            auto details = GetDeviceDetails();

            // Parse custom parameters if provided
            QMap<QString, QString> customParams;
            if (!Configs::dataManager->settingsRepo->sub_custom_hwid_params.isEmpty()) {
                QStringList pairs = Configs::dataManager->settingsRepo->sub_custom_hwid_params.split(',');
                for (const QString &pair : pairs) {
                    QString trimmed = pair.trimmed();
                    int eqPos = trimmed.indexOf('=');
                    if (eqPos > 0) {
                        QString key = trimmed.left(eqPos).trimmed();
                        QString value = trimmed.mid(eqPos + 1).trimmed();
                        // Validate: key must be one of the allowed parameters, value must not contain newlines
                        if (!key.isEmpty() && !value.isEmpty() &&
                            !value.contains('\n') && !value.contains('\r') &&
                            value.length() < 1000) { // Reasonable length limit
                            QString lowerKey = key.toLower();
                            // Only accept known parameter keys
                            if (lowerKey == "hwid" || lowerKey == "os" ||
                                lowerKey == "osversion" || lowerKey == "model") {
                                customParams[lowerKey] = value;
                            }
                        }
                    }
                }
            }

            // Use custom values if provided, otherwise use default values
            QString hwid = customParams.contains("hwid") ? customParams["hwid"] : details.hwid;
            QString os = customParams.contains("os") ? customParams["os"] : details.os;
            QString osVersion = customParams.contains("osversion") ? customParams["osversion"] : details.osVersion;
            QString model = customParams.contains("model") ? customParams["model"] : details.model;

            if (!hwid.isEmpty()) request.setRawHeader("x-hwid", hwid.toUtf8());
            if (!os.isEmpty()) request.setRawHeader("x-device-os", os.toUtf8());
            if (!osVersion.isEmpty()) request.setRawHeader("x-ver-os", osVersion.toUtf8());
            if (!model.isEmpty()) request.setRawHeader("x-device-model", model.toUtf8());
        }
        //
        auto _reply = accessManager.get(request);
        connect(_reply, &QNetworkReply::sslErrors, _reply, [](const QList<QSslError> &errors) {
            QStringList error_str;
            for (const auto &err: errors) {
                error_str << err.errorString();
            }
            MW_show_log(QString("SSL Errors: %1 %2").arg(error_str.join(","), Configs::dataManager->settingsRepo->net_insecure ? "(Ignored)" : ""));
        });
        // Wait for response
        QEventLoop loop;
        connect(_reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();

        //
        auto result = HTTPResponse{_reply->error() == QNetworkReply::NetworkError::NoError ? "" : _reply->errorString(),
                                       _reply->readAll(), _reply->rawHeaderPairs()};
        _reply->deleteLater();
        return result;
    }

    QString NetworkRequestHelper::GetHeader(const QList<QPair<QByteArray, QByteArray>> &header, const QString &name) {
        for (const auto &p: header) {
            if (QString(p.first).toLower() == name.toLower()) return p.second;
        }
        return "";
    }

    QString NetworkRequestHelper::DownloadAsset(const QString &url, const QString &fileName) {
        QNetworkRequest request;
        QNetworkAccessManager accessManager;
        request.setUrl(url);
        const auto proxyDecision = decideProxy(false);
        if (proxyDecision == ProxyDecision::Refuse) {
            return QObject::tr("Request with proxy but no profile started.");
        }
        if (proxyDecision == ProxyDecision::ThroughProxy) {
            QNetworkProxy p;
            p.setType(QNetworkProxy::HttpProxy);
            p.setHostName(Configs::dataManager->settingsRepo->inbound_address == "::" ? "127.0.0.1" : Configs::dataManager->settingsRepo->inbound_address);
            p.setPort(Configs::dataManager->settingsRepo->inbound_socks_port);
            if (Configs::dataManager->settingsRepo->inbound_auth) {
                p.setUser(Configs::dataManager->settingsRepo->inbound_user);
                p.setPassword(Configs::dataManager->settingsRepo->inbound_pass);
            }
            accessManager.setProxy(p);
        }
        if (Configs::dataManager->settingsRepo->net_insecure) {
            QSslConfiguration c;
            c.setPeerVerifyMode(QSslSocket::PeerVerifyMode::VerifyNone);
            request.setSslConfiguration(c);
        }

        auto _reply = accessManager.get(request);
        connect(_reply, &QNetworkReply::sslErrors, _reply, [](const QList<QSslError> &errors) {
            QStringList error_str;
            for (const auto &err: errors) {
                error_str << err.errorString();
            }
            MW_show_log(QString("SSL Errors: %1 %2").arg(error_str.join(","), Configs::dataManager->settingsRepo->net_insecure ? "(Ignored)" : ""));
        });
        connect(_reply, &QNetworkReply::downloadProgress, _reply, [&](qint64 bytesReceived, qint64 bytesTotal)
        {
            runOnUiThread([=]{
                GetMainWindow()->setDownloadReport(DownloadProgressReport{fileName, bytesReceived, bytesTotal}, true);
                GetMainWindow()->UpdateDataView();
            });
        });
        QEventLoop loop;
        connect(_reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        runOnUiThread([=]
        {
            GetMainWindow()->setDownloadReport({}, false);
            GetMainWindow()->UpdateDataView(true);
        });
        _reply->deleteLater();
        if(_reply->error() != QNetworkReply::NetworkError::NoError) {
            return _reply->errorString();
        }

        auto filePath = Configs::GetBasePath()+ "/" + fileName;
        auto file = QFile(filePath);
        if (file.exists()) {
            file.remove();
        }
        if (!file.open(QIODevice::WriteOnly)) {
            return QObject::tr("Could not open file.");
        }
        file.write(_reply->readAll());
        file.close();
        return "";
    }

    namespace {
        // Shared body for the two probes. Returns true only on a real HTTP response; any
        // transport error, timeout or empty status counts as a failure.
        bool probeWith(const QString &url, int timeoutMs, const QNetworkProxy &proxy) {
            QNetworkAccessManager am;
            am.setTransferTimeout(timeoutMs);
            am.setProxy(proxy);

            QNetworkRequest request{QUrl(url)};
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            request.setHeader(QNetworkRequest::KnownHeaders::UserAgentHeader,
                              Configs::dataManager->settingsRepo->GetUserAgent());
            if (Configs::dataManager->settingsRepo->net_insecure) {
                QSslConfiguration c;
                c.setPeerVerifyMode(QSslSocket::PeerVerifyMode::VerifyNone);
                request.setSslConfiguration(c);
            }

            auto *reply = am.get(request);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            // Belt and braces: transferTimeout should fire first, but never hang a caller.
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
            guard.start(timeoutMs + 1000);
            loop.exec();

            const bool ok = reply->isFinished() &&
                            reply->error() == QNetworkReply::NetworkError::NoError &&
                            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid();
            reply->abort();
            reply->deleteLater();
            return ok;
        }
    }

    bool NetworkRequestHelper::ProbeDirect(const QString &url, int timeoutMs) {
        // Explicit NoProxy: never inherit the application or system proxy, otherwise this
        // probe would answer the wrong question when the OS proxy is armed.
        return probeWith(url, timeoutMs, QNetworkProxy(QNetworkProxy::NoProxy));
    }

    bool NetworkRequestHelper::SystemProxyPointsAtInbound(QString *outDescription) {
        const auto* settings = Configs::dataManager->settingsRepo.get();
        const QString expectedHost = settings->inbound_address == "::" ? "127.0.0.1" : settings->inbound_address;
        const quint16 expectedPort = static_cast<quint16>(settings->inbound_socks_port);

        // Ask the platform the same question an application asks before opening a connection.
        QNetworkProxyQuery query{QUrl("http://cp.cloudflare.com/")};
        const auto proxies = QNetworkProxyFactory::systemProxyForQuery(query);

        QStringList seen;
        for (const auto &p : proxies) {
            if (p.type() == QNetworkProxy::NoProxy) {
                seen << QStringLiteral("direct");
                continue;
            }
            seen << QStringLiteral("%1:%2").arg(p.hostName()).arg(p.port());
            const bool sameHost = p.hostName() == expectedHost ||
                                  (p.hostName() == "localhost" && expectedHost == "127.0.0.1");
            if (sameHost && p.port() == expectedPort) {
                if (outDescription) outDescription->clear();
                return true;
            }
        }
        if (outDescription) {
            *outDescription = seen.isEmpty() ? QStringLiteral("direct") : seen.join(", ");
        }
        return false;
    }

    bool NetworkRequestHelper::ProbeThroughInbound(const QString &url, int timeoutMs) {
        const auto *settings = Configs::dataManager->settingsRepo.get();
        if (settings->disable_mixed_inbound) return false;

        QNetworkProxy p;
        p.setType(QNetworkProxy::HttpProxy);
        p.setHostName(settings->inbound_address == "::" ? "127.0.0.1" : settings->inbound_address);
        p.setPort(settings->inbound_socks_port);
        if (settings->inbound_auth) {
            p.setUser(settings->inbound_user);
            p.setPassword(settings->inbound_pass);
        }
        return probeWith(url, timeoutMs, p);
    }

} // namespace Configs_network

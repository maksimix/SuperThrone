#include "include/ui/mainwindow.h"

#include "include/stats/traffic/TrafficLooper.hpp"
#include "include/api/RPC.h"
#include "include/ui/utils//MessageBoxTimer.h"
#include "3rdparty/qv2ray/v2/proxy/QvProxyConfigurator.hpp"

#include <QInputDialog>
#include <QPushButton>
#include <QDesktopServices>
#include <QMessageBox>
#include <QDateTime>
#include <QJsonDocument>
#include <QSemaphore>

#include "include/configs/generate.h"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"

#include "include/sys/Process.hpp"

#include <algorithm>
#include <cmath>

#include <memory>

// rpc

using namespace API;

void MainWindow::setup_rpc(QLocalSocket *socket) {
    // The Client is long-lived and never recreated; on core restart we only
    // swap the underlying connection so worker threads holding `defaultClient`
    // never touch freed memory.
    QMutexLocker lock(&defaultClientMutex);
    if (defaultClient == nullptr) {
        defaultClient = new Client();
    }
    defaultClient->Reconnect(socket);

    // Loopers run for the lifetime of the app, start only once
    if (!rpc_started) {
        rpc_started = true;
        runOnNewThread([=] { Stats::trafficLooper->Loop(); });
        runOnNewThread([=] { Stats::connection_lister->Loop(); });
    }
}

void MainWindow::runURLTest(const QString& config, const QString& xrayConfig, bool useDefault, const QStringList& outboundTags, const QMap<QString, int>& tag2entID, int entID) {
    if (stopSpeedtest.load()) {
        MW_show_log(tr("Profile test aborted"));
        return;
    }

    libcore::TestReq req;
    for (const auto &item: outboundTags) {
        req.outbound_tags.push_back(item.toStdString());
    }
    req.config = config.toStdString();
    req.url = Configs::dataManager->settingsRepo->test_latency_url.toStdString();
    req.use_default_outbound = useDefault;
    req.max_concurrency = Configs::dataManager->settingsRepo->test_concurrent;
    req.test_timeout_ms = Configs::dataManager->settingsRepo->url_test_timeout_ms;
    req.xray_config = xrayConfig.toStdString();
    req.need_xray = !xrayConfig.isEmpty();

    auto done = new QMutex;
    done->lock();
    runOnNewThread([=,this]
    {
        bool ok;
        while (true)
        {
            QThread::msleep(200);
            if (done->try_lock()) break;
            auto resp = defaultClient->QueryURLTest(&ok);
            if (!ok || resp.results.empty())
            {
                continue;
            }

            bool needRefresh = false;
            QList<int> profileIDs;
            for (const auto& res : resp.results)
            {
                dataViewHtmlGenerator_.addTestProgress();
                UpdateDataView();
                int entid = -1;
                if (!tag2entID.empty()) {
                    entid = tag2entID.count(QString::fromStdString(res.outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(res.outbound_tag.value())];
                }
                if (entid == -1) {
                    continue;
                }
                profileIDs << entid;
                auto ent = Configs::dataManager->profilesRepo->GetProfile(entid);
                if (ent == nullptr) {
                    continue;
                }
                if (res.error.value().empty()) {
                ent->latency = res.latency_ms.value();
                } else {
                    if (QString::fromStdString(res.error.value()).contains("test aborted") ||
                        QString::fromStdString(res.error.value()).contains("context canceled")) ent->latency=0;
                    else {
                        ent->latency = -1;
                        MW_show_log(tr("[%1] test error: %2").arg(ent->outbound->DisplayTypeAndName(), QString::fromStdString(res.error.value())));
                    }
                }
                Configs::dataManager->profilesRepo->Save(ent);
                refreshProfileAfterTest(ent->id);
                needRefresh = true;
            }
            if (needRefresh)
            {
                UpdateDataView(true);
                runOnUiThread([=,this]{
                    refresh_proxy_list(profileIDs);
                });
            }
        }
        done->unlock();
        delete done;
    });
    bool rpcOK;
    auto result = defaultClient->Test(&rpcOK, req);
    done->unlock();
    //
    if (!rpcOK || result.results.empty()) return;

    for (const auto &res: result.results) {
        if (!tag2entID.empty()) {
            entID = tag2entID.count(QString::fromStdString(res.outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(res.outbound_tag.value())];
        }
        if (entID == -1) {
            MW_show_log(tr("Something is very wrong, the subject ent cannot be found!"));
            continue;
        }

        auto ent = Configs::dataManager->profilesRepo->GetProfile(entID);
        if (ent == nullptr) {
            MW_show_log(tr("Profile manager data is corrupted, try again."));
            continue;
        }

        if (res.error.value().empty()) {
            ent->latency = res.latency_ms.value();
        } else {
            if (QString::fromStdString(res.error.value()).contains("test aborted") ||
                QString::fromStdString(res.error.value()).contains("context canceled")) ent->latency=0;
            else {
                ent->latency = -1;
                MW_show_log(tr("[%1] test error: %2").arg(ent->outbound->DisplayTypeAndName(), QString::fromStdString(res.error.value())));
            }
        }
        Configs::dataManager->profilesRepo->Save(ent);
        refreshProfileAfterTest(ent->id);
    }
}

void MainWindow::runIPTest(const QString& config, const QString& xrayConfig, bool useDefault, const QStringList& outboundTags, const QMap<QString, int>& tag2entID, int entID) {
    if (stopSpeedtest.load()) {
        MW_show_log(tr("Profile test aborted"));
        return;
    }

    libcore::IPTestRequest req;
    for (const auto &item: outboundTags) {
        req.outbound_tags.push_back(item.toStdString());
    }
    req.config = config.toStdString();
    req.use_default_outbound = useDefault;
    req.max_concurrency = Configs::dataManager->settingsRepo->test_concurrent;
    req.test_timeout_ms = Configs::dataManager->settingsRepo->url_test_timeout_ms;
    req.xray_config = xrayConfig.toStdString();
    req.need_xray = !xrayConfig.isEmpty();

    auto done = new QMutex;
    done->lock();
    runOnNewThread([=,this]
    {
        bool ok;
        while (true)
        {
            QThread::msleep(200);
            if (done->try_lock()) break;
            auto resp = defaultClient->QueryIPTest(&ok);
            if (!ok || resp.results.empty())
            {
                continue;
            }

            bool needRefresh = false;
            QList<int> profileIDs;
            for (const auto& res : resp.results)
            {
                dataViewHtmlGenerator_.addTestProgress();
                UpdateDataView();
                int entid = -1;
                if (!tag2entID.empty()) {
                    entid = tag2entID.count(QString::fromStdString(res.outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(res.outbound_tag.value())];
                }
                if (entid == -1) {
                    continue;
                }
                profileIDs << entid;
                auto ent = Configs::dataManager->profilesRepo->GetProfile(entid);
                if (ent == nullptr) {
                    continue;
                }
                if (res.error.value().empty()) {
                    ent->ip_out = QString::fromStdString(res.ip.value());
                    ent->test_country = QString::fromStdString(res.country_code.value());
                } else {
                    if (!QString::fromStdString(res.error.value()).contains("test aborted") &&
                        !QString::fromStdString(res.error.value()).contains("context canceled")) {
                        MW_show_log(tr("[%1] IP test error: %2").arg(ent->outbound->DisplayTypeAndName(), QString::fromStdString(res.error.value())));
                    }
                    ent->ip_out.clear();
                    ent->test_country.clear();
                }
                Configs::dataManager->profilesRepo->Save(ent);
                refreshProfileAfterTest(ent->id);
                needRefresh = true;
            }
            if (needRefresh)
            {
                UpdateDataView(true);
                runOnUiThread([=,this]{
                    refresh_proxy_list(profileIDs);
                });
            }
        }
        done->unlock();
        delete done;
    });
    bool rpcOK;
    auto result = defaultClient->IPTest(&rpcOK, req);
    done->unlock();
    //
    if (!rpcOK || result.results.empty()) return;

    for (const auto &res: result.results) {
        if (!tag2entID.empty()) {
            entID = tag2entID.count(QString::fromStdString(res.outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(res.outbound_tag.value())];
        }
        if (entID == -1) {
            MW_show_log(tr("Something is very wrong, the subject ent cannot be found!"));
            continue;
        }

        auto ent = Configs::dataManager->profilesRepo->GetProfile(entID);
        if (ent == nullptr) {
            MW_show_log(tr("Profile manager data is corrupted, try again."));
            continue;
        }

        if (res.error.value().empty()) {
            ent->ip_out = QString::fromStdString(res.ip.value());
            ent->test_country = QString::fromStdString(res.country_code.value());
        } else {
            if (!QString::fromStdString(res.error.value()).contains("test aborted") &&
                !QString::fromStdString(res.error.value()).contains("context canceled")) {
                MW_show_log(tr("[%1] IP test error: %2").arg(ent->outbound->DisplayTypeAndName(), QString::fromStdString(res.error.value())));
            }
            ent->ip_out.clear();
            ent->test_country.clear();
        }
        Configs::dataManager->profilesRepo->Save(ent);
        refreshProfileAfterTest(ent->id);
    }
}

void MainWindow::urltest_current_group(const QList<int>& profileIDs, bool silentIfBusy) {
    if (profileIDs.isEmpty()) {
        return;
    }
    if (!speedtestRunning.tryLock()) {
        if (silentIfBusy) return;
        MessageBoxWarning(software_name, tr("The last url test did not exit completely, please wait. If it persists, please restart the program."));
        return;
    }

    runOnNewThread([this, profileIDs]() {
        stopSpeedtest.store(false);
        dataViewHtmlGenerator_.seedLatencyTest(DataViewHtmlGenerator::LatencyTestPanelState::Kind::Url, profileIDs.size());
        UpdateDataView(true);
        auto speedTestFunc = [=, this](const QList<std::shared_ptr<Configs::Profile>>& profileSlice, const QList<int>& ids) {
            auto buildObject = Configs::BuildTestConfig(profileSlice);
            if (!buildObject->error.isEmpty()) {
                MW_show_log(tr("Failed to build test config for batch: ") + buildObject->error);
                return;
            }

            std::atomic<int> counter(0);
            auto testCount = buildObject->fullConfigs.size() + (!buildObject->outboundTags.empty());
            for (const auto &entID: buildObject->fullConfigs.keys()) {
                auto configStr = buildObject->fullConfigs[entID];
                auto func = [this, &counter, testCount, configStr, entID]() {
                    runURLTest(configStr, "", true, {}, {}, entID);
                    ++counter;
                    if (counter.load() == testCount) {
                        speedtestRunning.unlock();
                    }
                };
                parallelCoreCallPool->start(func);
            }

            if (!buildObject->outboundTags.empty()) {
                auto func = [this, &buildObject, &counter, testCount]() {
                    auto xrayConf = buildObject->isXrayNeeded ? QJsonObject2QString(buildObject->xrayConfig, false) : "";
                    runURLTest(QJsonObject2QString(buildObject->coreConfig, false),xrayConf, false, buildObject->outboundTags, buildObject->tag2entID);
                    ++counter;
                    if (counter.load() == testCount) {
                        speedtestRunning.unlock();
                    }
                };
                parallelCoreCallPool->start(func);
            }
            if (testCount == 0) speedtestRunning.unlock();

            speedtestRunning.lock();
            MW_show_log("URL test for batch done.");
            runOnUiThread([=,this]{
                refresh_proxy_list(ids);
            });
        };
        std::shared_ptr<Configs::Group> currentGroup;
        for (int i=0;i<profileIDs.length();i+=100) {
            if (stopSpeedtest.load()) break;
            auto profileIDsSlice = profileIDs.mid(i, 100);
            auto profiles = Configs::dataManager->profilesRepo->GetProfileBatch(profileIDsSlice);
            if (!currentGroup && !profiles.isEmpty()) {
                currentGroup = Configs::dataManager->groupsRepo->GetGroup(profiles[0]->gid);
            }
            speedTestFunc(profiles, profileIDsSlice);
        }
        dataViewHtmlGenerator_.clearTestSections();
        UpdateDataView(true);
        speedtestRunning.unlock();
        if (currentGroup->auto_clear_unavailable) {
            MW_show_log("URL test finished, clearing unavailable profiles...");
            runOnUiThread([=, this] {
               clearUnavailableProfiles(false, profileIDs);
            });
        }
        MW_show_log(tr("URL test finished!"));
    });
}

void MainWindow::stopTests() {
    stopSpeedtest.store(true);
    bool ok;
    defaultClient->StopTests(&ok);

    if (!ok) {
        MW_show_log(tr("Failed to stop tests"));
    }
}

void MainWindow::url_test_current() {
    last_test_time = QDateTime::currentSecsSinceEpoch();
    ui->label_running->setText(tr("Testing"));

    runOnNewThread([=,this] {
        libcore::TestReq req;
        req.test_current = true;
        req.url = Configs::dataManager->settingsRepo->test_latency_url.toStdString();

        bool rpcOK;
        auto result = defaultClient->Test(&rpcOK, req);
        if (!rpcOK || result.results.empty()) return;

        auto latency = result.results[0].latency_ms.value();
        last_test_time = QDateTime::currentSecsSinceEpoch();

        runOnUiThread([=,this] {
            if (!result.results[0].error.value().empty()) {
                MW_show_log(QString("UrlTest error: %1").arg(QString::fromStdString(result.results[0].error.value())));
            }
            if (latency <= 0) {
                ui->label_running->setText(tr("Test Result") + ": " + tr("Unavailable"));
            } else if (latency > 0) {
                ui->label_running->setText(tr("Test Result") + ": " + QString("%1 ms").arg(latency));
            }
        });
    });
}

void MainWindow::iptest_current_group(const QList<int>& profileIDs) {
    if (profileIDs.isEmpty()) {
        return;
    }
    if (!speedtestRunning.tryLock()) {
        MessageBoxWarning(software_name, tr("The last test did not exit completely, please wait. If it persists, please restart the program."));
        return;
    }

    runOnNewThread([this, profileIDs]() {
        stopSpeedtest.store(false);
        dataViewHtmlGenerator_.seedLatencyTest(DataViewHtmlGenerator::LatencyTestPanelState::Kind::Ip, profileIDs.size());
        UpdateDataView(true);
        auto ipTestFunc = [=, this](const QList<std::shared_ptr<Configs::Profile>>& profileSlice, const QList<int>& ids) {
            auto buildObject = Configs::BuildTestConfig(profileSlice);
            if (!buildObject->error.isEmpty()) {
                MW_show_log(tr("Failed to build test config for batch: ") + buildObject->error);
                return;
            }

            std::atomic<int> counter(0);
            auto testCount = buildObject->fullConfigs.size() + (!buildObject->outboundTags.empty());
            for (const auto &entID: buildObject->fullConfigs.keys()) {
                auto configStr = buildObject->fullConfigs[entID];
                auto func = [this, &counter, testCount, configStr, entID]() {
                    runIPTest(configStr, "", true, {}, {}, entID);
                    ++counter;
                    if (counter.load() == testCount) {
                        speedtestRunning.unlock();
                    }
                };
                parallelCoreCallPool->start(func);
            }

            if (!buildObject->outboundTags.empty()) {
                auto func = [this, &buildObject, &counter, testCount]() {
                    auto xrayConf = buildObject->isXrayNeeded ? QJsonObject2QString(buildObject->xrayConfig, false) : "";
                    runIPTest(QJsonObject2QString(buildObject->coreConfig, false), xrayConf, false, buildObject->outboundTags, buildObject->tag2entID);
                    ++counter;
                    if (counter.load() == testCount) {
                        speedtestRunning.unlock();
                    }
                };
                parallelCoreCallPool->start(func);
            }
            if (testCount == 0) speedtestRunning.unlock();

            speedtestRunning.lock();
            MW_show_log("IP test for batch done.");
            runOnUiThread([=,this]{
                refresh_proxy_list(ids);
            });
        };
        for (int i = 0; i < profileIDs.length(); i += 100) {
            if (stopSpeedtest.load()) break;
            auto profileIDsSlice = profileIDs.mid(i, 100);
            auto profiles = Configs::dataManager->profilesRepo->GetProfileBatch(profileIDsSlice);
            ipTestFunc(profiles, profileIDsSlice);
        }
        dataViewHtmlGenerator_.clearTestSections();
        UpdateDataView(true);
        speedtestRunning.unlock();
        MW_show_log(tr("IP test finished!"));
    });
}

bool MainWindow::speedtest_current_group(const QList<int>& profileIDs, bool testCurrent,
                                         std::function<void(bool completed)> onFinished, bool silentIfBusy)
{
    if (profileIDs.isEmpty() && !testCurrent) {
        return false;
    }
    if (!speedtestRunning.tryLock()) {
        // A periodic call must not pop up a warning; it can retry on the next timer tick.
        if (!silentIfBusy) {
            MessageBoxWarning(software_name, tr("The last test did not finish completely, please wait. If it persists, please restart the program."));
        } else {
            MW_show_log(tr("Speedtest skipped: another test is already running."));
        }
        return false;
    }

    currentUnderTest.store(testCurrent);

    runOnNewThread([this, profileIDs, testCurrent, onFinished]() {
        stopSpeedtest.store(false);
        if (!testCurrent)
        {
            dataViewHtmlGenerator_.seedSpeedTest(profileIDs.size());
            UpdateDataView(true);
            auto speedTestFunc = [=, this](const QList<std::shared_ptr<Configs::Profile>>& profileSlice) {
                auto buildObject = Configs::BuildTestConfig(profileSlice);
                if (!buildObject->error.isEmpty()) {
                    MW_show_log(tr("Failed to build batch test config: ") + buildObject->error);
                    return;
                }

                for (const auto &entID: buildObject->fullConfigs.keys()) {
                    auto configStr = buildObject->fullConfigs[entID];
                    runSpeedTest(configStr, "", true, false, {}, {}, entID);
                }

                if (!buildObject->outboundTags.empty()) {
                    auto xrayConf = buildObject->isXrayNeeded ? QJsonObject2QString(buildObject->xrayConfig, true) : "";
                    runSpeedTest(QJsonObject2QString(buildObject->coreConfig, false), xrayConf, false, false, buildObject->outboundTags, buildObject->tag2entID, -1);
                }
            };
            const bool countryMode =
                Configs::dataManager->settingsRepo->speed_test_mode == Configs::TestConfig::COUNTRY;
            // Country mode measures latency only and the core already fans a 100-profile
            // batch out internally (country_concurrency), so one call per 100 stays serial.
            // Bandwidth modes need one core instance per profile, so the parallelism has to
            // happen here: run speedtest_concurrent of those calls at a time.
            int concurrency = countryMode ? 1 : Configs::dataManager->settingsRepo->speedtest_concurrent;
            concurrency = std::clamp(concurrency, 1, 32);

            if (concurrency <= 1) {
                int stepSize = countryMode ? 100 : 1;
                for (int i=0;i<profileIDs.length();i+=stepSize) {
                    if (stopSpeedtest.load()) break;
                    auto profileIDsSlice = profileIDs.mid(i, stepSize);
                    auto profiles = Configs::dataManager->profilesRepo->GetProfileBatch(profileIDsSlice);
                    speedTestFunc(profiles);
                }
            } else {
                speedtestPool->setMaxThreadCount(concurrency);
                // Marks the batch as fanned out: runSpeedTest then skips the live progress
                // poller, whose core-side "current result" slot is a single shared value
                // and would misattribute readings between concurrent tests.
                speedtestFanout.store(concurrency);
                // Not named "slots": that is a Qt keyword macro and expands to nothing here.
                QSemaphore testSlots(concurrency);
                for (const int id : profileIDs) {
                    if (stopSpeedtest.load()) break;
                    testSlots.acquire();
                    if (stopSpeedtest.load()) {
                        testSlots.release();
                        break;
                    }
                    speedtestPool->start([=, this, &testSlots] {
                        speedTestFunc(Configs::dataManager->profilesRepo->GetProfileBatch({id}));
                        testSlots.release();
                    });
                }
                // Reclaiming every permit only succeeds once all workers have released.
                testSlots.acquire(concurrency);
                speedtestFanout.store(1);
            }
        } else
        {
            dataViewHtmlGenerator_.seedSpeedTest(1);
            runSpeedTest("", "", true, true, {}, {}, -1);
            currentUnderTest.store(false);
        }
        const bool completed = !stopSpeedtest.load();
        dataViewHtmlGenerator_.clearTestSections();
        UpdateDataView(true);
        speedtestRunning.unlock();
        runOnUiThread([=,this]{
            refresh_proxy_list(profileIDs);
            MW_show_log(tr("Speedtest finished!"));
            // Unconditional: a cancelled batch still has to hand control back, otherwise any
            // state the caller armed for the duration of the test is never released.
            if (onFinished) onFinished(completed);
        });
    });
    return true;
}

void MainWindow::querySpeedtest(const QMap<QString, int>& tag2entID, bool testCurrent, int entID)
{
    bool ok;
    auto res = defaultClient->QueryCurrentSpeedTests(&ok);
    if (!ok || !res.is_running.value())
    {
        return;
    }
    if (!testCurrent && !tag2entID.empty()) {
        entID = tag2entID.count(QString::fromStdString(res.result.value().outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(res.result.value().outbound_tag.value())];
    }
    auto profile = testCurrent ? running : Configs::dataManager->profilesRepo->GetProfile(entID);
    if (profile == nullptr)
    {
        return;
    }
    runOnUiThread([=, this]
    {
        dataViewHtmlGenerator_.setSpeedtestProgress(profile->outbound->name, res.result.value());
        UpdateDataView();

        if (res.result.value().error.value().empty() && !res.result.value().cancelled.value())
        {
            if (!res.result.value().dl_speed.value().empty()) profile->dl_speed = QString::fromStdString(res.result.value().dl_speed.value());
            if (!res.result.value().ul_speed.value().empty()) profile->ul_speed = QString::fromStdString(res.result.value().ul_speed.value());
            if (profile->latency <= 0 && res.result.value().latency.value() > 0) profile->latency = res.result.value().latency.value();
            if (!res.result->server_country.value().empty()) profile->test_country = CountryNameToCode(QString::fromStdString(res.result.value().server_country.value()));
            refresh_proxy_list({profile->id});
        }
    });
}

void MainWindow::queryCountryTest(const QMap<QString, int>& tag2entID, bool testCurrent, int entID)
{
    bool ok;
    auto res = defaultClient->QueryCountryTestResults(&ok);
    if (!ok || res.results.empty())
    {
        return;
    }
    for (const auto& result : res.results)
    {
        dataViewHtmlGenerator_.addTestProgress();
        UpdateDataView();
        if (!testCurrent && !tag2entID.empty()) {
            entID = tag2entID.count(QString::fromStdString(result.outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(result.outbound_tag.value())];
        }
        auto profile = testCurrent ? running : Configs::dataManager->profilesRepo->GetProfile(entID);
        if (profile == nullptr)
        {
            return;
        }
        runOnUiThread([=, this]
        {
            if (result.error.value().empty() && !result.cancelled.value())
            {
                if (profile->latency <= 0 && result.latency.value() > 0) profile->latency = result.latency.value();
                if (!result.server_country.value().empty()) profile->test_country = CountryNameToCode(QString::fromStdString(result.server_country.value()));
                refresh_proxy_list({profile->id});
            }
        });
    }
    UpdateDataView(true);
}


void MainWindow::runSpeedTest(const QString& config, const QString& xrayConfig, bool useDefault, bool testCurrent, const QStringList& outboundTags, const QMap<QString, int>& tag2entID, int entID)
{
    if (stopSpeedtest.load()) {
        MW_show_log(tr("Profile speed test aborted"));
        return;
    }

    libcore::SpeedTestRequest req;
    auto speedtestConf = Configs::dataManager->settingsRepo->speed_test_mode;
    for (const auto &item: outboundTags) {
        req.outbound_tags.push_back(item.toStdString());
    }
    req.config = config.toStdString();
    req.use_default_outbound = useDefault;
    req.test_download = speedtestConf == Configs::TestConfig::FULL || speedtestConf == Configs::TestConfig::DL;
    req.test_upload = speedtestConf == Configs::TestConfig::FULL || speedtestConf == Configs::TestConfig::UL;
    req.simple_download = speedtestConf == Configs::TestConfig::SIMPLEDL;
    req.simple_download_addr = Configs::dataManager->settingsRepo->simple_dl_url.toStdString();
    req.test_current = testCurrent;
    req.timeout_ms = Configs::dataManager->settingsRepo->speed_test_timeout_ms;
    req.only_country = speedtestConf == Configs::TestConfig::COUNTRY;
    req.country_concurrency = Configs::dataManager->settingsRepo->test_concurrent;
    req.xray_config = xrayConfig.toStdString();
    req.need_xray = !xrayConfig.isEmpty();

    if (speedtestConf != Configs::TestConfig::COUNTRY) {
        dataViewHtmlGenerator_.addTestProgress();
        UpdateDataView();
    }

    // Live progress polling reads one core-wide "current result" slot, so it is only
    // meaningful while a single test is in flight. When the batch is fanned out we rely on
    // the completion counter (addTestProgress above) plus the authoritative RPC results.
    const bool pollProgress = speedtestFanout.load() <= 1;
    QMutex* doneMu = nullptr;
    if (pollProgress) {
        doneMu = new QMutex;
        doneMu->lock();
        runOnNewThread([=,this]
        {
            while (true) {
                QThread::msleep(100);
                if (doneMu->tryLock())
                {
                    break;
                }
                if (speedtestConf == Configs::TestConfig::COUNTRY)
                {
                    queryCountryTest(tag2entID, testCurrent, entID);
                } else
                {
                    querySpeedtest(tag2entID, testCurrent, entID);
                }
            }
            doneMu->unlock();
            delete doneMu;
        });
    }
    bool rpcOK;
    auto result = defaultClient->SpeedTest(&rpcOK, req);
    if (doneMu != nullptr) doneMu->unlock();
    //
    if (!rpcOK || result.results.empty()) return;

    for (const auto &res: result.results) {
        if (testCurrent) entID = running ? running->id : -1;
        else if (!tag2entID.empty()) {
            entID = tag2entID.count(QString::fromStdString(res.outbound_tag.value())) == 0 ? -1 : tag2entID[QString::fromStdString(res.outbound_tag.value())];
        }
        if (entID == -1) {
            MW_show_log(tr("Something is very wrong, the subject ent cannot be found!"));
            continue;
        }

        auto ent = Configs::dataManager->profilesRepo->GetProfile(entID);
        if (ent == nullptr) {
            MW_show_log(tr("Profile manager data is corrupted, try again."));
            continue;
        }

        if (res.cancelled.value()) continue;

        if (res.error.value().empty()) {
            ent->dl_speed = QString::fromStdString(res.dl_speed.value());
            ent->ul_speed = QString::fromStdString(res.ul_speed.value());
            if (ent->latency <= 0 && res.latency.value() > 0) ent->latency = res.latency.value();
            if (!res.server_country.value().empty()) ent->test_country = CountryNameToCode(QString::fromStdString(res.server_country.value()));
        } else {
            ent->dl_speed = "N/A";
            ent->ul_speed = "N/A";
            ent->latency = -1;
            ent->test_country = "";
            MW_show_log(tr("[%1] speed test error: %2").arg(ent->outbound->DisplayTypeAndName(), QString::fromStdString(res.error.value())));
        }
        Configs::dataManager->profilesRepo->Save(ent);
        refreshProfileAfterTest(ent->id);
        // First-run bootstrap: connect to this server right away if it works and we are
        // still offline, without waiting for the rest of the batch to finish.
        autopilot_on_test_result(ent->id);
    }
}

bool MainWindow::set_system_dns(bool set, bool save_set) {
    if (!Configs::dataManager->settingsRepo->enable_dns_server) {
        MW_show_log(tr("You need to enable hijack DNS server first"));
        return false;
    }
    if (!get_elevated_permissions(4)) {
        return false;
    }
    bool rpcOK;
    QString res;
    if (set) {
        res = defaultClient->SetSystemDNS(&rpcOK, false);
    } else {
        res = defaultClient->SetSystemDNS(&rpcOK, true);
    }
    if (!rpcOK) {
        MW_show_log(tr("Failed to set system dns: ") + res);
        return false;
    }
    if (save_set) Configs::dataManager->settingsRepo->system_dns_set = set;
    return true;
}

bool MainWindow::healthCheckCurrentProfile(const std::shared_ptr<Configs::Profile>& ent, QString& error, int& latency) {
    latency = 0;
    error.clear();
    if (ent == nullptr) {
        error = tr("Profile is empty");
        return false;
    }

    libcore::TestReq req;
    req.test_current = true;
    auto url = Configs::dataManager->settingsRepo->test_latency_url.trimmed();
    if (url.isEmpty()) {
        url = "http://cp.cloudflare.com/";
    }
    req.url = url.toStdString();
    req.test_timeout_ms = Configs::dataManager->settingsRepo->url_test_timeout_ms;

    bool rpcOK = false;
    auto result = defaultClient->Test(&rpcOK, req);
    if (!rpcOK) {
        error = tr("Core RPC call failed");
        return false;
    }
    if (result.results.empty()) {
        error = tr("No healthcheck result");
        return false;
    }

    const auto& res = result.results[0];
    latency = res.latency_ms.value();
    if (!res.error.value().empty()) {
        error = QString::fromStdString(res.error.value());
        return false;
    }
    return true;
}

long double MainWindow::profileSpeedProduct(const std::shared_ptr<Configs::Profile>& ent) const {
    if (ent == nullptr || ent->latency < 0) return 0;
    const long double dl = static_cast<long double>(Configs::bitrateToBps(ent->dl_speed));
    const long double ul = static_cast<long double>(Configs::bitrateToBps(ent->ul_speed));
    if (!std::isfinite(dl) || !std::isfinite(ul) || dl <= 0 || ul <= 0) return 0;
    return dl * ul;
}

std::shared_ptr<Configs::Profile> MainWindow::selectAutoSwitchCandidate(const std::shared_ptr<Configs::Group>& group, const QSet<int>& triedIds) const {
    if (group == nullptr) return nullptr;

    const auto groupProfileIds = group->AutoSwitchProfiles();
    struct RankedProfile {
        std::shared_ptr<Configs::Profile> profile;
        long double speedProduct;
        int groupIndex;
    };

    QList<RankedProfile> candidates;
    for (int groupIndex = 0; groupIndex < groupProfileIds.size(); ++groupIndex) {
        const int id = groupProfileIds[groupIndex];
        if (triedIds.contains(id)) continue;
        auto profile = Configs::dataManager->profilesRepo->GetProfile(id);
        if (profile == nullptr || profile->outbound == nullptr || profile->outbound->invalid) continue;
        if (profile->type == "direct") continue;
        const long double speedProduct = profileSpeedProduct(profile);
        if (speedProduct <= 0) continue;
        candidates.append({profile, speedProduct, groupIndex});
    }
    if (candidates.isEmpty()) return nullptr;

    // Always retry selected Auto profiles by download*upload. Invalid, unavailable,
    // unmeasured, zero and negative results are deliberately not fallback candidates.
    std::sort(candidates.begin(), candidates.end(),
              [](const RankedProfile& a, const RankedProfile& b) {
                  if (a.speedProduct != b.speedProduct) {
                      return a.speedProduct > b.speedProduct;
                  }
                  if (a.groupIndex != b.groupIndex) {
                      return a.groupIndex < b.groupIndex;
                  }
                  return a.profile->id < b.profile->id;
              });

    return candidates.first().profile;
}

void MainWindow::resetAutoSwitchSpeedMeasurement(const std::shared_ptr<Configs::Profile>& ent) {
    if (ent == nullptr) return;
    ent->dl_speed = "0.00Kbps";
    ent->ul_speed = "0.00Kbps";
    // Every caller reached here because the profile just failed to serve traffic, so whatever
    // latency it last measured is no longer true either. 0 renders as "not tested" rather than
    // advertising a stale "45 ms"; -1 is reserved for a profile a test proved unavailable, and
    // unlike -1 it does not change the ranking (the zeroed speeds already de-rank it).
    ent->latency = 0;
    Configs::dataManager->profilesRepo->Save(ent);
    refreshProfileAfterTest(ent->id);
}

void MainWindow::autoSpeedTestAndSwitch() {
    if (Configs::dataManager->settingsRepo->prepare_exit) return;

    // A group test that runs during an outage writes latency=-1 and "N/A" over every profile,
    // which zeroes the whole speed ranking; auto-switch then falls back to "first structurally
    // valid profile" until the next scheduled test, up to an hour later. The connectivity check
    // is deliberately the active probe further down and not the cheap networkOffline flag:
    // Windows reports Reachability::Site/Local for some adapter setups (a TUN device among
    // them), and trusting that here would disable the periodic test for good.

    // Prefer the running profile's group; fall back to the visible group so the periodic
    // test still refreshes data when nothing is connected.
    std::shared_ptr<Configs::Group> group;
    if (running != nullptr) group = Configs::dataManager->groupsRepo->GetGroup(running->gid);
    if (group == nullptr) group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr || group->archive) return;

    // Periodic auto tests only need profiles that can actually participate in
    // auto-switching. Manual group tests still use the full profile list.
    auto profileIDs = group->AutoSwitchProfiles();
    if (profileIDs.isEmpty()) return;

    // A whole-group bandwidth test saturates the uplink for its duration. Landing that on a
    // user who is mid-call or mid-download is worse than a slightly stale ranking, so wait
    // for a quiet moment - but not forever, or a permanently busy link would never re-rank.
    const int deferKbps = Configs::dataManager->settingsRepo->autopilot_defer_test_kbps;
    if (deferKbps > 0 && running != nullptr && Stats::trafficLooper->proxy != nullptr) {
        const double busyBytesPerSec = Stats::trafficLooper->proxy->downlink_rate +
                                       Stats::trafficLooper->proxy->uplink_rate;
        if (busyBytesPerSec > deferKbps * 1024.0 && autopilotTestDeferrals < 3) {
            ++autopilotTestDeferrals;
            MW_show_log("[Autopilot] " + tr("Link is busy (%1 KB/s); postponing the group speed test (%2/3).")
                .arg(static_cast<int>(busyBytesPerSec / 1024.0)).arg(autopilotTestDeferrals));
            return;
        }
    }
    autopilotTestDeferrals = 0;

    // ProbeDirect blocks for up to 4s per endpoint, so the confirmation has to leave the UI
    // thread. speedtest_current_group is already called from workers elsewhere (autopilot
    // bootstrap), so starting it from here is no change in kind.
    runOnNewThread([this, profileIDs, groupName = group->name] {
        if (autopilot_offline()) {
            MW_show_log(tr("Skipping the periodic speed test: no route to the internet."));
            return;
        }
        MW_show_log(tr("Auto speed test started for group: %1").arg(groupName));
        speedtest_current_group(profileIDs, false, [this](bool completed) { if (completed) autoSwitchBySpeed(); }, true);
    });
}

void MainWindow::autoSwitchBySpeed(bool afterBootstrap) {
    if (!Configs::dataManager->settingsRepo->auto_switch_enabled) return;

    // One snapshot for the whole function. This runs on a worker thread and `running` is
    // written from other workers (profile_start sets it, profile_stop nulls it); guarding
    // once and then dereferencing again across a SQLite round trip and a full group ranking
    // is a genuine use-after-null window, not a theoretical one.
    const auto current = running;
    if (current == nullptr) return;

    auto group = Configs::dataManager->groupsRepo->GetGroup(current->gid);
    if (group == nullptr) return;

    auto* settings = Configs::dataManager->settingsRepo.get();
    const long double currentSpeedProduct = profileSpeedProduct(current);

    // Everything below only damps OPTIMISATION. A server that is actually broken is handled
    // by the watchdog and by profile_start's own walk, neither of which consults any of this,
    // so none of these guards can keep the user on a dead connection. The cold-start settle
    // is likewise exempt: that server was picked for being first to answer, not for being good.
    if (currentSpeedProduct > 0 && !afterBootstrap) {
        // 1. Dwell time. Without it the periodic test can move the user every single round,
        //    and each move is a real reconnect the user sees.
        int minUptimeMins = settings->auto_switch_min_uptime_mins;
        if (minUptimeMins < 0) minUptimeMins = 0;
        const qint64 since = runningSinceMs.load();
        if (minUptimeMins > 0 && since > 0) {
            const qint64 upMs = QDateTime::currentMSecsSinceEpoch() - since;
            if (upMs < static_cast<qint64>(minUptimeMins) * 60000) {
                MW_show_log(tr("Auto-switch: staying on %1 for now (connected %2 min, minimum %3 min).")
                    .arg(current->outbound ? current->outbound->DisplayTypeAndName() : current->name)
                    .arg(upMs / 60000).arg(minUptimeMins));
                return;
            }
        }

        // 2. Good enough. Past a certain speed the difference is not something anyone
        //    notices, whereas the reconnect it would cost certainly is.
        const int goodEnoughMbps = settings->auto_switch_good_enough_mbps;
        if (goodEnoughMbps > 0) {
            const double currentDlBps = Configs::bitrateToBps(current->dl_speed);
            if (currentDlBps >= goodEnoughMbps * 1e6) {
                MW_show_log(tr("Auto-switch: %1 already delivers %2 Mbps; not switching for speed.")
                    .arg(current->outbound ? current->outbound->DisplayTypeAndName() : current->name)
                    .arg(static_cast<int>(currentDlBps / 1e6)));
                return;
            }
        }
    }

    // The initial switch and every retry use exactly the same ranking function.
    auto best = selectAutoSwitchCandidate(group, QSet<int>{});
    if (best == nullptr || best->id == current->id) return;

    const long double bestSpeedProduct = profileSpeedProduct(best);
    if (bestSpeedProduct <= 0) return;

    int threshold = settings->auto_switch_speed_threshold;
    if (threshold < 0) threshold = 0;

    bool shouldSwitch;
    if (currentSpeedProduct <= 0) {
        // No usable measurement for the running server: any faster peer wins.
        shouldSwitch = true;
    } else {
        // Strictly greater: landing exactly on the threshold is not an improvement worth a
        // reconnect, and with noisy measurements it would oscillate around the boundary.
        shouldSwitch = bestSpeedProduct * 100.0L > currentSpeedProduct * (100.0L + threshold);
    }
    if (!shouldSwitch) {
        if (currentSpeedProduct > 0) {
            const int gainPercent = static_cast<int>((bestSpeedProduct / currentSpeedProduct - 1.0L) * 100.0L);
            MW_show_log(tr("Auto-switch: best alternative is only %1% better (need more than %2%); staying put.")
                .arg(gainPercent).arg(threshold));
        }
        return;
    }

    const int bestId = best->id;
    MW_show_log(tr("Auto-switch by speed product: switching to %1 (better than the current server by more than %2%)")
        .arg(best->outbound ? best->outbound->DisplayTypeAndName() : best->name)
        .arg(threshold));
    const bool silent = Configs::dataManager->settingsRepo->autopilot_enabled;
    runOnUiThread([=, this] { profile_start(bestId, silent); });
}

void MainWindow::profile_start(int _id, bool silent) {
    if (Configs::dataManager->settingsRepo->prepare_exit) return;

    // Hard gate: nothing may connect unless the mandated route profile is the active one.
    if (!autopilot_route_ready()) {
        const auto msg = tr("Cannot start: the required route profile \"%1\" is not selected.")
            .arg(Configs::dataManager->settingsRepo->autopilot_route_name);
        MW_show_log("[Autopilot] " + msg);
        if (!silent) runOnUiThread([=, this] { MessageBoxWarning(software_name, msg); });
        // Prepare it in the background so the next watchdog tick can connect.
        runOnNewThread([this] { autopilot_resolve_route(true); });
        return;
    }
#ifdef Q_OS_LINUX
    if (Configs::dataManager->settingsRepo->enable_dns_server && Configs::dataManager->settingsRepo->dns_server_listen_port <= 1024) {
        if (!get_elevated_permissions()) {
            MW_show_log(QString("Failed to get admin access, cannot listen on port %1 without it").arg(Configs::dataManager->settingsRepo->dns_server_listen_port));
            return;
        }
    }
#endif

    auto ents = get_now_selected_list();
    auto ent = (_id < 0 && !ents.isEmpty()) ? Configs::dataManager->profilesRepo->GetProfile(ents.first()) : Configs::dataManager->profilesRepo->GetProfile(_id);
    if (ent == nullptr) return;

    if (select_mode) {
        emit profile_selected(ent->id);
        select_mode = false;
        refresh_status();
        return;
    }

    auto group = Configs::dataManager->groupsRepo->GetGroup(ent->gid);
    if (group == nullptr || group->archive) return;

    auto profile_start_stage2 = [=, this](const std::shared_ptr<Configs::Profile>& startEnt, bool showErrors) {
        auto result = Configs::BuildSingBoxConfig(startEnt);
        if (!result->error.isEmpty()) {
            if (showErrors) {
                runOnUiThread([=, this] { MessageBoxWarning(tr("BuildConfig return error"), result->error); });
            } else {
                MW_show_log(tr("BuildConfig return error: ") + result->error);
            }
            return false;
        }

        libcore::LoadConfigReq req;
        req.core_config = QJsonObject2QString(result->coreConfig, true).toStdString();
        req.tun_ipv4_cidr = result->tunIPv4CIDR.toStdString();
        req.disable_stats = Configs::dataManager->settingsRepo->disable_traffic_stats;
        req.xray_config = QJsonObject2QString(result->xrayConfig, true).toStdString();
        req.need_xray = !result->xrayConfig.isEmpty();
        if (!result->extraCoreData->path.isEmpty())
        {
            req.need_extra_process = true;
            req.extra_process_path = result->extraCoreData->path.toStdString();
            req.extra_process_args = result->extraCoreData->args.toStdString();
            req.extra_process_conf = result->extraCoreData->config.toStdString();
            req.extra_no_out = result->extraCoreData->noLog;
        }
        //
        bool rpcOK;
        QString error = defaultClient->Start(&rpcOK, req);
        if (!rpcOK) {
            return false;
        }
        if (!error.isEmpty()) {
            if (error.contains("configure tun interface")) {
                if (showErrors) {
                    runOnUiThread([=, this] {

                        QMessageBox msg(
                            QMessageBox::Information,
                            tr("Tun device misbehaving"),
                            tr("If you have trouble starting VPN, you can force reset Core process here and then try starting the profile again. The error is %1").arg(error),
                            QMessageBox::NoButton,
                            this
                        );
                        msg.addButton(tr("Reset"), QMessageBox::ActionRole);
                        auto cancel = msg.addButton(tr("Cancel"), QMessageBox::ActionRole);

                        msg.setDefaultButton(cancel);
                        msg.setEscapeButton(cancel);

                        int r = msg.exec() - 2;
                        if (r == 0) {
                            StopVPNProcess();
                        }
                    });
                } else {
                    MW_show_log(tr("Tun device misbehaving: ") + error);
                }
                return false;
            }
            if (showErrors) {
                runOnUiThread([=] { MessageBoxWarning("LoadConfig return error", error); });
            } else {
                MW_show_log(tr("LoadConfig return error: ") + error);
            }
            return false;
        }
        //
        Stats::trafficLooper->SetChainGroups(result->chainGroups);
        Stats::trafficLooper->loop_enabled = true;
        Stats::connection_lister->suspend = false;

        const int previousStartedId = Configs::dataManager->settingsRepo->started_id;
        Configs::dataManager->settingsRepo->UpdateStartedId(startEnt->id);
        running = startEnt;
        runningSinceMs.store(QDateTime::currentMSecsSinceEpoch());
        set_system_proxy(false);

        runOnUiThread([=, this] {
            refresh_status();
            QList<int> refreshIds{startEnt->id};
            if (previousStartedId >= 0 && previousStartedId != startEnt->id) {
                refreshIds << previousStartedId;
            }
            refresh_proxy_list(refreshIds);

            auto resp = NetworkRequestHelper::HttpGet("http://ip-api.com/json/", false, true);
            if (resp.error.isEmpty()) {
                QJsonDocument doc = QJsonDocument::fromJson(resp.data);
                if (doc.isObject()) {
                    QJsonObject obj = doc.object();
                    QString city = obj["city"].toString();
                    QString countryName = obj["country"].toString();
                    QString countryCode = obj["countryCode"].toString();
                    if (running) running->runningCountryInfo = QString("%1 %2, %3").arg(CountryCodeToFlag(countryCode), countryName, city);
                    refresh_status();
                }
            }
        });

        return true;
    };

    if (!mu_starting.tryLock()) {
        if (silent) MW_show_log(tr("Another profile is starting..."));
        else MessageBoxWarning(software_name, tr("Another profile is starting..."));
        return;
    }
    if (!mu_stopping.tryLock()) {
        if (silent) MW_show_log(tr("Another profile is stopping..."));
        else MessageBoxWarning(software_name, tr("Another profile is stopping..."));
        mu_starting.unlock();
        return;
    }
    mu_stopping.unlock();

    // check core state
    if (!Configs::dataManager->settingsRepo->core_running) {
        runOnThread(
            [=, this] {
                MW_show_log(tr("Try to start the config, but the core has not listened to the RPC port, so restart it..."));
                core_process->start_profile_when_core_is_up = ent->id;
                core_process->Restart();
            },
            DS_cores);
        mu_starting.unlock();
        return; // let CoreProcess call profile_start when core is up
    }

    // timeout message (an unattended start must never leave a modal dialog behind)
    QMessageBox* restartMsgbox = nullptr;
    MessageBoxTimer* restartMsgboxTimer = nullptr;
    if (!silent) {
        restartMsgbox = new QMessageBox(QMessageBox::Question, software_name, tr("If there is no response for a long time, it is recommended to restart the software."),
                                       QMessageBox::Yes | QMessageBox::No, this);
        connect(restartMsgbox, &QMessageBox::accepted, this, [=,this] { MW_dialog_message(MwMessage::RestartProgram, {}); });
        restartMsgboxTimer = new MessageBoxTimer(this, restartMsgbox, 10000);
    }

    runOnNewThread([=, this] {
        // stop current running
        if (running != nullptr) {
            profile_stop(false, false, true);
            mu_stopping.lock();
            mu_stopping.unlock();
        }

        if (!Configs::dataManager->settingsRepo->auto_switch_enabled) {
            MW_show_log(">>>>>>>> " + tr("Starting profile %1").arg(ent->outbound->DisplayTypeAndName()));
            if (!profile_start_stage2(ent, !silent)) {
                MW_show_log("<<<<<<<< " + tr("Failed to start profile %1").arg(ent->outbound->DisplayTypeAndName()));
            }
        } else {
            QSet<int> triedIds;
            auto currentEnt = ent;
            bool startedAndAvailable = false;

            while (currentEnt != nullptr) {
                // The gate was checked once on entry, but the config is built here, per
                // candidate, and generate.cpp re-reads current_route_id live. A route change
                // (menu click, routes dialog) during this walk would otherwise build with the
                // wrong profile and route unmatched traffic direct while the UI still claims
                // the mandated one. Re-assert instead of burning the rest of the group.
                if (!autopilot_route_ready()) {
                    MW_show_log("[Autopilot] " + tr("Route profile changed mid-start; aborting this attempt."));
                    break;
                }
                // Bandwidth tests and a congested link make health checks lie. Never let a
                // machine-wide outage de-rank servers that are probably fine.
                if (Configs::dataManager->settingsRepo->autopilot_enabled && autopilot_offline()) {
                    MW_show_log("[Autopilot] " + tr("No connectivity; pausing the server walk."));
                    break;
                }
                triedIds.insert(currentEnt->id);
                MW_show_log(">>>>>>>> " + tr("Starting profile %1").arg(currentEnt->outbound->DisplayTypeAndName()));

                if (!profile_start_stage2(currentEnt, !silent && currentEnt->id == ent->id)) {
                    MW_show_log("<<<<<<<< " + tr("Failed to start profile %1").arg(currentEnt->outbound->DisplayTypeAndName()));
                    resetAutoSwitchSpeedMeasurement(currentEnt);
                    currentEnt = selectAutoSwitchCandidate(group, triedIds);
                    if (currentEnt != nullptr) {
                        MW_show_log(tr("Trying next server in group by speed: %1").arg(currentEnt->outbound->DisplayTypeAndName()));
                    }
                    continue;
                }

                QString healthError;
                int healthLatency = 0;
                if (healthCheckCurrentProfile(currentEnt, healthError, healthLatency)) {
                    if (healthLatency > 0) currentEnt->latency = healthLatency;
                    Configs::dataManager->profilesRepo->Save(currentEnt);
                    refreshProfileAfterTest(currentEnt->id);
                    MW_show_log("<<<<<<<< " + tr("Profile %1 is available (%2 ms)").arg(currentEnt->outbound->DisplayTypeAndName()).arg(healthLatency));
                    startedAndAvailable = true;
                    break;
                }

                MW_show_log("[Warn] " + tr("Profile %1 is unavailable after start: %2")
                    .arg(currentEnt->outbound->DisplayTypeAndName(), healthError));
                resetAutoSwitchSpeedMeasurement(currentEnt);
                profile_stop(false, true, false);

                currentEnt = selectAutoSwitchCandidate(group, triedIds);
                if (currentEnt != nullptr) {
                    MW_show_log(tr("Switching to next server in group by speed: %1").arg(currentEnt->outbound->DisplayTypeAndName()));
                }
            }

            if (!startedAndAvailable) {
                const int previousStartedId = Configs::dataManager->settingsRepo->started_id;
                Configs::dataManager->settingsRepo->UpdateStartedId(-1919);
                MW_show_log("[Warn] " + tr("No available server found in this group."));
                if (previousStartedId >= 0) {
                    runOnUiThread([=, this] {
                        refresh_status();
                        refresh_proxy_list({previousStartedId});
                    });
                }
            }
        }
        mu_starting.unlock();
        // cancel timeout
        if (restartMsgboxTimer != nullptr) {
            runOnUiThread([=] {
                restartMsgboxTimer->cancel();
                restartMsgboxTimer->deleteLater();
                restartMsgbox->deleteLater();
            });
        }
    });
}

void MainWindow::profile_stop(bool crash, bool block, bool manual) {
    if (running == nullptr) {
        return;
    }
    auto id = running->id;

    auto profile_stop_stage2 = [=,this] {
        if (currentUnderTest.load()) {
            bool ok;
            defaultClient->StopTests(&ok);
            if (!ok) MW_show_log("Failed to stop profile tests!");
        }
        if (!crash) {
            bool rpcOK;
            QString error = defaultClient->Stop(&rpcOK);
            if (rpcOK && !error.isEmpty()) {
                runOnUiThread([=,this] { MessageBoxWarning(tr("Stop return error"), error); });
                return false;
            } else if (!rpcOK) {
                return false;
            }
        }
        // Fail-closed: while autopilot is going to reconnect, leave the OS proxy pointing at
        // our (now dead) inbound. Apps get "connection refused" for the few seconds it takes,
        // instead of quietly falling back to a direct route outside the tunnel. Clearing it
        // here is still correct on a real shutdown or when the user turns system proxy off,
        // both of which clear it on their own paths.
        if (autopilot_keep_proxy_armed()) {
            MW_show_log("[Autopilot] " + tr("Keeping the system proxy armed while reconnecting (fail-closed)."));
        } else {
            set_system_proxy(true);
        }
        return true;
    };

    if (!mu_stopping.tryLock()) {
        return;
    }

    // Touches QTableWidget, so it must run on the GUI thread. Under autopilot profile_stop is
    // routinely called from the profile_start walk worker and from DS_cores, not just the UI.
    runOnUiThread([this] { UpdateConnectionListWithRecreate({}); });

    runOnNewThread([=, this] {
        Stats::trafficLooper->loop_enabled = false;
        Stats::connection_lister->suspend = true;
        Stats::trafficLooper->loop_mutex.lock();
        Stats::trafficLooper->UpdateAll();
        Stats::trafficLooper->loop_mutex.unlock();

        QMessageBox* restartMsgbox;
        MessageBoxTimer* restartMsgboxTimer;
        runOnUiThread([=, this, &restartMsgbox, &restartMsgboxTimer] {
            restartMsgbox = new QMessageBox(QMessageBox::Question, software_name, tr("If there is no response for a long time, it is recommended to restart the software."),
                             QMessageBox::Yes | QMessageBox::No, this);
            connect(restartMsgbox, &QMessageBox::accepted, this, [=] { MW_dialog_message(MwMessage::RestartProgram, {}); });
            restartMsgboxTimer = new MessageBoxTimer(this, restartMsgbox, 5000);
        }, true);

        // do stop
        MW_show_log(">>>>>>>> " + tr("Stopping profile %1").arg(running->outbound->DisplayTypeAndName()));
        if (!profile_stop_stage2()) {
            MW_show_log("<<<<<<<< " + tr("Failed to stop, please restart the program."));
        }

        if (manual) Configs::dataManager->settingsRepo->UpdateStartedId(-1919);
        running = nullptr;
        runningSinceMs.store(0);

        runOnUiThread([=, this, &restartMsgboxTimer, &restartMsgbox] {
            restartMsgboxTimer->cancel();
            restartMsgboxTimer->deleteLater();
            restartMsgbox->deleteLater();

            refresh_status();
            refresh_proxy_list({id});

            mu_stopping.unlock();
        }, true);
    }, block);
}

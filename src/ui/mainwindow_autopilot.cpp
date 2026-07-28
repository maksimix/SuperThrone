#include "include/ui/mainwindow.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QNetworkInformation>
#include <QTimer>

#include <algorithm>
#include <atomic>

#include "include/configs/generate.h"
#include "include/configs/sub/GroupUpdater.hpp"
#include "include/database/GroupsRepo.h"
#include "include/database/ProfilesRepo.h"
#include "include/database/RoutesRepo.h"
#include "include/global/HTTPRequestHelper.hpp"
#include "include/sys/AutoRun.hpp"
#include "include/sys/Process.hpp"

// Autopilot: the unattended "always connected" scenario.
//
// Everything here is idempotent and re-runs from scratch on every launch, so a reboot
// (with autostart on) replays the exact same sequence:
//
//   1. enforce the operating modes  - system proxy only, TUN never auto-enabled
//   2. enforce autostart            - so a reboot comes back on its own
//   3. enforce the route profile    - the mandated profile must exist and be selected,
//                                     nothing is allowed to connect without it
//   4. refresh every subscription   - and keep refreshing on the timer
//   5. bootstrap the connection     - reconnect to the remembered server, or (first run)
//                                     speed-test the group and grab the first server that
//                                     answers while the rest of the batch keeps testing
//   6. keep it alive                - a watchdog health-checks the live profile and walks
//                                     to the next best server, forever
//   7. keep the app current         - periodic silent in-place self-update

namespace {
    // "Bypass Russia", "bypass_russia" and "Bypass  russia" all name the same profile.
    QString canonicalRouteName(QString name) {
        name.replace('_', ' ');
        return name.simplified().toCaseFolded();
    }

    constexpr int kMinWatchdogSecs = 10;
    constexpr int kMinSubUpdateMins = 30;
    constexpr int kMinAppUpdateMins = 30;
    // Give the tunnel a moment to come up before the first release-feed request, which
    // may itself need the proxy to get through.
    constexpr int kFirstAppUpdateDelayMs = 2 * 60 * 1000;
    // Longest a bootstrap/route latch may stay armed before it is treated as wedged.
    constexpr qint64 kLatchDeadlineMs = 15 * 60 * 1000;
    // How long a freshly launched core gets to connect before the watchdog restarts it.
    constexpr qint64 kCoreBootGraceMs = 15 * 1000;
    // A flapping link (Wi-Fi roaming, a VPN adapter settling) emits several Online edges in a
    // row; without this every one of them would queue another whole-group latency test.
    constexpr qint64 kReconnectRetestMinMs = 60 * 1000;

    // Diagnostic only - never a decision input. The direct probes used to gate connecting and
    // failing over, and on a selectively jammed site (Cloudflare/Google dead, domestic alive,
    // proxies alive) that read as "machine offline" around the clock: the app refused to
    // connect to servers the user could start by hand. Whether a server works is decided by
    // actually trying it; this merely writes one line of network context into the log.
    // ya.ru is in the list exactly for that log line: it tells full outage apart from
    // selective jamming. Throttled, since callers sit inside a 30-second watchdog.
    void logDirectNetState() {
        static std::atomic<qint64> lastMs{0};
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 prev = lastMs.load();
        if (now - prev < 60 * 1000) return;
        if (!lastMs.compare_exchange_strong(prev, now)) return;

        struct Probe { const char* name; const char* url; };
        static constexpr Probe kProbes[] = {
            {"cloudflare", "http://cp.cloudflare.com/"},
            {"gstatic", "http://www.gstatic.com/generate_204"},
            {"ya.ru", "http://ya.ru/"},
        };
        QStringList parts;
        int okCount = 0;
        for (const auto& p : kProbes) {
            const bool ok = NetworkRequestHelper::ProbeDirect(QString::fromLatin1(p.url), 4000);
            okCount += ok ? 1 : 0;
            parts << QString::fromLatin1("%1=%2").arg(QLatin1String(p.name), ok ? QLatin1String("OK") : QLatin1String("down"));
        }
        const QString verdict = okCount == static_cast<int>(std::size(kProbes))
                                    ? QObject::tr("direct internet is fine")
                                : okCount == 0
                                    ? QObject::tr("no direct internet at all")
                                    : QObject::tr("selective jamming: partial direct internet");
        MW_show_log("[Net] " + parts.join(", ") + " - " + verdict);
    }

    bool isConnectableProfile(const std::shared_ptr<Configs::Profile>& ent) {
        if (ent == nullptr || ent->outbound == nullptr || ent->outbound->invalid) return false;
        return ent->type != "direct";
    }

    bool groupHasConnectableProfile(const std::shared_ptr<Configs::Group>& group) {
        if (group == nullptr || group->archive) return false;
        for (int id : group->Profiles()) {
            if (isConnectableProfile(Configs::dataManager->profilesRepo->GetProfile(id))) return true;
        }
        return false;
    }
}

void MainWindow::autopilot_notice(const QString& message) {
    {
        QMutexLocker lock(&autopilotNoticeMutex);
        if (autopilotLastNotice == message) return;
        autopilotLastNotice = message;
    }
    MW_show_log("[Autopilot] " + message);
}

void MainWindow::autopilot_clear_notice() {
    QMutexLocker lock(&autopilotNoticeMutex);
    autopilotLastNotice.clear();
}

std::shared_ptr<Configs::Group> MainWindow::autopilot_group() const {
    // Preference order: the live profile's group, then the remembered one, then whichever
    // group the user is looking at.
    std::shared_ptr<Configs::Group> group;
    if (auto current = running) group = Configs::dataManager->groupsRepo->GetGroup(current->gid);
    if (group == nullptr && Configs::dataManager->settingsRepo->remember_id >= 0) {
        if (auto ent = Configs::dataManager->profilesRepo->GetProfile(Configs::dataManager->settingsRepo->remember_id)) {
            group = Configs::dataManager->groupsRepo->GetGroup(ent->gid);
        }
    }
    if (group == nullptr) group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group != nullptr && group->archive) group = nullptr;
    if (groupHasConnectableProfile(group)) return group;

    // The preferred group is empty: typically the stock "Default" tab on an install whose
    // first subscription landed in a new group. Take the first group that actually has
    // servers instead of reporting "nothing to connect to" forever.
    for (int gid : Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        auto candidate = Configs::dataManager->groupsRepo->GetGroup(gid);
        if (groupHasConnectableProfile(candidate)) return candidate;
    }
    return group;
}

QList<int> MainWindow::autopilot_mark_and_list_profiles(const std::shared_ptr<Configs::Group>& group) {
    if (group == nullptr) return {};

    // Auto-switch candidacy drives both selectAutoSwitchCandidate() and the periodic
    // group test. Subscription refreshes add profiles unmarked, so re-mark the whole
    // group every time instead of trusting whatever survived the last import.
    if (group->AutoSwitchProfileCount() != static_cast<int>(group->Profiles().size())) {
        group->SetAllAutoSwitchProfiles(true);
        Configs::dataManager->groupsRepo->Save(group);
        runOnUiThread([this] { updateAutoSwitchSelectionUi(); });
    }

    QList<int> ids;
    for (int id : group->Profiles()) {
        if (isConnectableProfile(Configs::dataManager->profilesRepo->GetProfile(id))) ids << id;
    }
    return ids;
}

std::shared_ptr<Configs::Profile> MainWindow::autopilot_pick_target(const std::shared_ptr<Configs::Group>& group,
                                                                   const QSet<int>& triedIds) const {
    if (group == nullptr) return nullptr;

    // Best measured server first; that is exactly the ranking auto-switch uses.
    if (auto best = selectAutoSwitchCandidate(group, triedIds)) return best;

    // Nothing has a usable measurement yet (fresh subscription, cleared results). Fall
    // back to the first structurally valid profile so we still get *a* connection up.
    for (int id : group->Profiles()) {
        if (triedIds.contains(id)) continue;
        auto ent = Configs::dataManager->profilesRepo->GetProfile(id);
        if (isConnectableProfile(ent)) return ent;
    }
    return nullptr;
}

void MainWindow::autopilot_enforce_modes(bool resetTun) {
    auto* settings = Configs::dataManager->settingsRepo.get();
    // The watchdog calls this on every tick, so only touch the DB when something drifted.
    bool changed = false;

    // System proxy is the only transport autopilot is allowed to arm, and it cannot be
    // armed at all while the mixed inbound is off.
    if (settings->disable_mixed_inbound) {
        settings->disable_mixed_inbound = false;
        changed = true;
        MW_show_log("[Autopilot] " + tr("Mixed inbound was disabled; re-enabled it because system proxy is required."));
    }
    if (!settings->remember_system_proxy) {
        settings->remember_system_proxy = true;
        changed = true;
    }
    if (!settings->spmode_system_proxy) {
        set_spmode_system_proxy(true, false);
        changed = true;
    }
    // Reconcile, don't assume. spmode_system_proxy only records what WE last intended; the
    // registry is shared with the whole OS. Another VPN client, Settings -> Proxy, a GPO or a
    // browser extension can point it away from us, and every probe we have would still pass
    // (the inbound is dialled directly) while 100% of browser traffic egresses with the real
    // IP behind a fully green UI. Re-issuing SetSystemProxy is idempotent and costs
    // microseconds, so just do it on every pass rather than tracking a flag.
    if (running != nullptr && settings->spmode_system_proxy) {
        QString actual;
        if (!NetworkRequestHelper::SystemProxyPointsAtInbound(&actual)) {
            // Say it out loud: something outside this app moved the OS off our tunnel, and a
            // silent repair would hide that entirely.
            MW_show_log("[Autopilot] " + tr("System proxy had drifted (OS reports: %1) - re-applying.").arg(actual));
        }
        set_system_proxy(false);
    }

    // TUN must never come up on its own: clear both restore paths (the remembered state
    // and the elevated-restart flag) so no launch can auto-enable it.
    if (settings->remember_tun) {
        settings->remember_tun = false;
        changed = true;
    }
    if (settings->flag_restart_tun_on) {
        settings->flag_restart_tun_on = false;
        MW_show_log("[Autopilot] " + tr("Ignoring the TUN restart flag: TUN mode is never enabled automatically."));
    }
    if (resetTun && settings->spmode_vpn) {
        MW_show_log("[Autopilot] " + tr("TUN mode was active; turning it off (system proxy only)."));
        set_spmode_vpn(false, false);
        changed = true;
    }

    // Remember the live server across restarts, and let profile_start()'s own
    // health-check-and-retry loop run so a dead server is replaced immediately.
    if (!settings->remember_enable) {
        settings->remember_enable = true;
        changed = true;
    }
    if (!settings->auto_switch_enabled) {
        settings->auto_switch_enabled = true;
        changed = true;
    }
    ui->actionRemember_last_proxy->setChecked(true);
    ui->checkBox_AutoSwitch->setChecked(true);

    if (changed) {
        settings->Save();
        refresh_status();
    }
}

void MainWindow::autopilot_enforce_autorun() {
    // schtasks blocks for a while, so callers run this off the UI thread.
    if (AutoRun_IsEnabled()) return;
    MW_show_log("[Autopilot] " + tr("Enabling start with system so a reboot replays this scenario."));
    AutoRun_SetEnabled(true);
    runOnUiThread([this] { ui->actionStart_with_system->setChecked(AutoRun_IsEnabled()); });
}

void MainWindow::autopilot_enforce_subscriptions() {
    auto* settings = Configs::dataManager->settingsRepo.get();

    // sub_auto_update encodes "disabled" as a negative value. Autopilot always wants it on.
    int minutes = qAbs(settings->sub_auto_update);
    if (minutes < kMinSubUpdateMins) minutes = kMinSubUpdateMins;
    if (settings->sub_auto_update != minutes) {
        settings->sub_auto_update = minutes;
        settings->Save();
    }
    TM_auto_update_subsctiption_Reset_Minute(minutes);

    // Periodic group speed test, which also drives the switch to a better server.
    int speedtestMinutes = qAbs(settings->auto_speedtest_update);
    if (speedtestMinutes < 5) speedtestMinutes = 60;
    if (settings->auto_speedtest_update != speedtestMinutes) {
        settings->auto_speedtest_update = speedtestMinutes;
        settings->Save();
    }
    TM_auto_speedtest_Reset_Minute(speedtestMinutes);

    MW_show_log("[Autopilot] " + tr("Subscriptions refresh every %1 min, group speed test every %2 min.")
        .arg(minutes).arg(speedtestMinutes));
}

QString MainWindow::autopilot_resolve_remote_name(const QString& wanted) {
    // The repo path is case-sensitive, so a mismatched name 404s and the route gate would
    // never open. Ask the tree for the real spelling and match case-insensitively, so an
    // upstream rename or a differently-cased setting still resolves.
    auto resp = NetworkRequestHelper::HttpGet("https://api.github.com/repos/throneproj/routeprofiles/git/trees/profile");
    if (!resp.error.isEmpty()) return {};

    const QString target = QString(wanted).replace('_', ' ').simplified().toCaseFolded();
    QJsonObject tree = QString2QJsonObject(resp.data);
    for (const QJsonValue entry : tree["tree"].toArray()) {
        QString path = entry["path"].toString();
        if (path.section('.', -1) != QString("json")) continue;
        path.chop(5); // drop ".json"
        if (QString(path).replace('_', ' ').simplified().toCaseFolded() == target) return path;
    }
    return {};
}

QList<std::shared_ptr<Configs::RouteRule>> MainWindow::autopilot_download_route_rules(const QString& remote) {
    auto fetch = [](const QString& name) {
        return NetworkRequestHelper::HttpGet(Configs::get_jsdelivr_link(
            "https://raw.githubusercontent.com/throneproj/routeprofiles/profile/" + name + ".json"));
    };

    auto resp = fetch(remote);
    if (!resp.error.isEmpty()) {
        // A 404 here means the configured spelling does not exist upstream. Resolve the real
        // one from the repo tree and remember it, instead of retrying a dead URL forever.
        if (const QString actual = autopilot_resolve_remote_name(remote);
            !actual.isEmpty() && actual != remote) {
            MW_show_log("[Autopilot] " + tr("Route profile \"%1\" is published as \"%2\"; using that.")
                .arg(remote, actual));
            Configs::dataManager->settingsRepo->autopilot_route_remote = actual;
            Configs::dataManager->settingsRepo->Save();
            resp = fetch(actual);
        }
    }
    if (!resp.error.isEmpty()) {
        // The watchdog retries this every tick, so don't repeat an unchanged failure.
        autopilot_notice(tr("Failed to download route profile \"%1\": %2").arg(remote, resp.error));
        return {};
    }

    QString parseError;
    auto rules = Configs::RouteProfile::parseJsonArray(QString2QJsonArray(resp.data), &parseError);
    // parseError is now advisory: individual unresolvable rules are skipped rather than
    // failing the whole profile. Only an empty result means we got nothing usable.
    if (rules.isEmpty()) {
        autopilot_notice(tr("Downloaded route profile \"%1\" is not usable: %2").arg(remote, parseError));
        return {};
    }
    if (!parseError.isEmpty()) {
        MW_show_log("[Autopilot] " + tr("Route profile \"%1\": some rules were skipped:\n%2").arg(remote, parseError.trimmed()));
    }
    Configs::dataManager->settingsRepo->autopilot_route_updated_at =
        static_cast<int>(QDateTime::currentSecsSinceEpoch());
    Configs::dataManager->settingsRepo->Save();
    return rules;
}

void MainWindow::autopilot_refresh_route_rules() {
    auto* settings = Configs::dataManager->settingsRepo.get();
    const int days = settings->autopilot_route_refresh_days;
    if (days <= 0) return;

    const QString remote = settings->autopilot_route_remote.trimmed();
    if (remote.isEmpty()) return;

    const qint64 age = QDateTime::currentSecsSinceEpoch() - static_cast<qint64>(settings->autopilot_route_updated_at);
    if (settings->autopilot_route_updated_at > 0 && age < static_cast<qint64>(days) * 24 * 3600) return;

    const QString wanted = canonicalRouteName(settings->autopilot_route_name);
    std::shared_ptr<Configs::RouteProfile> target;
    for (const auto& route : Configs::dataManager->routesRepo->GetAllRouteProfiles()) {
        if (route != nullptr && canonicalRouteName(route->name) == wanted) { target = route; break; }
    }
    if (target == nullptr) return; // resolve_route will create it from scratch instead

    // Only one network fetch of this file at a time; resolve_route uses the same latch.
    bool expected = false;
    if (!autopilotRouteResolving.compare_exchange_strong(expected, true)) return;
    autopilotRouteResolvingMs.store(QDateTime::currentMSecsSinceEpoch());
    auto rules = autopilot_download_route_rules(remote);
    autopilotRouteResolving.store(false);
    autopilotRouteResolvingMs.store(0);
    if (rules.isEmpty()) return;

    // Refreshed at startup, before a connection exists, so replacing the rules never yanks
    // routing out from under a live session.
    target->Rules.clear();
    target->Rules << rules;
    Configs::dataManager->routesRepo->Save(target);
    MW_show_log("[Autopilot] " + tr("Route profile \"%1\" rules refreshed (%2 rules).")
        .arg(target->name).arg(rules.size()));
}

int MainWindow::autopilot_resolve_route(bool allowDownload) {
    auto* settings = Configs::dataManager->settingsRepo.get();
    const QString wanted = canonicalRouteName(settings->autopilot_route_name);
    if (wanted.isEmpty()) return settings->current_route_id;

    auto select = [=, this](const std::shared_ptr<Configs::RouteProfile>& route) {
        if (settings->current_route_id != route->id || settings->active_routing != route->name) {
            settings->current_route_id = route->id;
            settings->active_routing = route->name;
            settings->Save();
            autopilot_clear_notice(); // the route gate just opened; drop any stale reason
            MW_show_log("[Autopilot] " + tr("Route profile \"%1\" selected.").arg(route->name));
            runOnUiThread([this] { refresh_status(); });
        }
        return route->id;
    };

    for (const auto& route : Configs::dataManager->routesRepo->GetAllRouteProfiles()) {
        if (route != nullptr && canonicalRouteName(route->name) == wanted) return select(route);
    }

    if (!allowDownload) return -1;
    // Only one download attempt may be in flight; the watchdog also calls in here.
    bool expected = false;
    if (!autopilotRouteResolving.compare_exchange_strong(expected, true)) return -1;
    autopilotRouteResolvingMs.store(QDateTime::currentMSecsSinceEpoch());

    const QString remote = settings->autopilot_route_remote.trimmed();
    if (remote.isEmpty()) {
        MW_show_log("[Autopilot] " + tr("Route profile \"%1\" is missing and no remote name is configured.")
            .arg(settings->autopilot_route_name));
        autopilotRouteResolving.store(false);
        return -1;
    }

    // No "downloading..." line: the watchdog retries this every tick, and the outcome
    // below (selected / deduped failure) already says everything useful.
    auto rules = autopilot_download_route_rules(remote);
    if (rules.isEmpty()) {
        autopilotRouteResolving.store(false);
        return -1;
    }

    auto chain = Configs::RoutesRepo::NewRouteProfile();
    chain->name = settings->autopilot_route_name;
    // Matches the manual "Download Profiles" behaviour: a bypass list routes everything
    // that did not match a rule through the proxy.
    chain->defaultOutboundID = remote.startsWith("bypass", Qt::CaseInsensitive) ? Configs::proxyID : Configs::directID;
    chain->Rules.clear();
    chain->Rules << rules;
    if (!Configs::dataManager->routesRepo->AddRouteProfile(chain)) {
        MW_show_log("[Autopilot] " + tr("Failed to store route profile \"%1\".").arg(chain->name));
        autopilotRouteResolving.store(false);
        return -1;
    }

    autopilotRouteResolving.store(false);
    return select(chain);
}

bool MainWindow::autopilot_keep_proxy_armed() const {
    const auto* settings = Configs::dataManager->settingsRepo.get();
    if (!settings->autopilot_enabled || !settings->autopilot_fail_closed) return false;
    if (settings->prepare_exit) return false;      // shutting down: the proxy must be released
    if (!settings->spmode_system_proxy) return false; // user turned system proxy off
    return true;
}

bool MainWindow::autopilot_route_allows(int routeId) const {
    const auto* settings = Configs::dataManager->settingsRepo.get();
    if (!settings->autopilot_enabled) return true;
    const QString wanted = canonicalRouteName(settings->autopilot_route_name);
    if (wanted.isEmpty()) return true;
    auto candidate = Configs::dataManager->routesRepo->GetRouteProfile(routeId);
    return candidate != nullptr && canonicalRouteName(candidate->name) == wanted;
}

bool MainWindow::autopilot_route_ready() {
    auto* settings = Configs::dataManager->settingsRepo.get();
    if (!settings->autopilot_enabled) return true;
    const QString wanted = canonicalRouteName(settings->autopilot_route_name);
    if (wanted.isEmpty()) return true;

    auto active = Configs::dataManager->routesRepo->GetRouteProfile(settings->current_route_id);
    return active != nullptr && canonicalRouteName(active->name) == wanted;
}

void MainWindow::autopilot_bootstrap() {
    auto* settings = Configs::dataManager->settingsRepo.get();
    if (settings->prepare_exit) return;
    // One bootstrap at a time: a subscription refresh reports each group separately, and a
    // second pass must not clear the flag the in-flight test is still relying on.
    if (autopilotBootstrapping.load()) return;
    // Everything below ends up calling the core (config validation, then the test RPCs).
    // autopilot_tick and profile_start both gate on this; the bootstrap must too, or a batch
    // launched before the core is up records nothing at all and the cold-start
    // "connect to the first server that answers" never fires. The tick re-invokes us.
    if (!settings->core_running) {
        autopilot_notice(tr("Core is not up yet; will bootstrap once it is."));
        return;
    }
    if (!autopilot_route_ready()) {
        autopilot_notice(tr("Waiting for route profile \"%1\" before connecting.")
            .arg(settings->autopilot_route_name));
        return;
    }

    auto group = autopilot_group();
    if (group == nullptr) {
        autopilot_notice(tr("No usable group to connect from yet."));
        return;
    }

    auto profileIDs = autopilot_mark_and_list_profiles(group);
    if (profileIDs.isEmpty()) {
        autopilot_notice(tr("Group \"%1\" has no server yet - add a subscription and it will connect on its own.")
            .arg(group->name));
        return;
    }

    // Warm start: the remembered server is still around, so take it immediately instead
    // of waiting out a whole speed test with no connection.
    std::shared_ptr<Configs::Profile> remembered;
    if (settings->remember_id >= 0) remembered = Configs::dataManager->profilesRepo->GetProfile(settings->remember_id);
    const bool haveRemembered = remembered != nullptr && group->HasProfile(remembered->id) &&
                                remembered->outbound != nullptr && !remembered->outbound->invalid;

    autopilotBootstrapDone.store(true);

    if (running == nullptr && haveRemembered) {
        MW_show_log("[Autopilot] " + tr("Reconnecting to the last server: %1")
            .arg(remembered->outbound->DisplayTypeAndName()));
        profile_start(remembered->id, true);
        // Deliberately no speed test here. Firing a 6-way dl+ul batch at the same moment
        // saturates the NIC that profile_start's own health check is trying to measure over,
        // which makes healthy servers look dead and zeroes their ranking. The periodic
        // TM_auto_speedtest owns measurement from here on.
        MW_show_log("[Autopilot] " + tr("Measurement is left to the periodic test so it cannot fight the connect."));
        return;
    }

    // Cold start: nothing to reconnect to. Let the group test itself hand us the first
    // server that answers (see autopilot_on_test_result) and keep testing the rest.
    const bool cold = running == nullptr && !haveRemembered;
    if (cold) {
        autopilotBootstrapConnected.store(false);
        autopilotBootstrapArmedMs.store(QDateTime::currentMSecsSinceEpoch());
        autopilotBootstrapping.store(true);
    }

    autopilot_clear_notice(); // we have work to do again; let the next real problem speak up
    MW_show_log("[Autopilot] " + tr("Speed testing %1 profile(s) in group \"%2\"%3")
        .arg(profileIDs.size())
        .arg(group->name,
             cold ? tr(" - will connect to the first server that answers") : QString()));

    const bool started = speedtest_current_group(profileIDs, false, [this](bool completed) {
        // Release the latch FIRST and on every path. It gates the whole watchdog, so if a
        // cancel could skip this the app would sit with no health check for the rest of the
        // process lifetime - which is exactly what "Stop testing" used to cause.
        autopilotBootstrapping.store(false);
        if (!completed) {
            MW_show_log("[Autopilot] " + tr("Speed test was cancelled; resuming normal supervision."));
            autopilot_tick();
            return;
        }
        // "connect to a proper server once testing is done": ranked by download*upload.
        // afterBootstrap: the current pick is the provisional first-to-answer one, so let it
        // settle onto the ranked winner without waiting out the dwell timer.
        autoSwitchBySpeed(true);
        // If the whole batch failed there is nothing to switch to; make sure we are at
        // least trying something rather than sitting disconnected.
        if (running == nullptr) autopilot_tick();
    }, true);

    if (!started && cold) {
        // No batch means no completion callback, so don't leave the bootstrap flag armed
        // for some unrelated later test to trip over.
        autopilotBootstrapping.store(false);
        autopilot_tick();
    }
}

void MainWindow::autopilot_on_test_result(int profileId) {
    if (!Configs::dataManager->settingsRepo->autopilot_enabled) return;
    if (!autopilotBootstrapping.load() || autopilotBootstrapConnected.load()) return;
    if (Configs::dataManager->settingsRepo->prepare_exit) return;
    if (!autopilot_route_ready()) return;

    auto ent = Configs::dataManager->profilesRepo->GetProfile(profileId);
    if (ent == nullptr || ent->outbound == nullptr || ent->outbound->invalid) return;
    // A positive latency means the outbound actually completed a request through the
    // core, which is the earliest trustworthy "this server works" signal we get.
    if (ent->latency <= 0 && profileSpeedProduct(ent) <= 0) return;

    bool expected = false;
    if (!autopilotBootstrapConnected.compare_exchange_strong(expected, true)) return;

    MW_show_log("[Autopilot] " + tr("First working server found during the test, connecting now: %1")
        .arg(ent->outbound->DisplayTypeAndName()));
    const int id = ent->id;
    runOnUiThread([=, this] { profile_start(id, true); });
}

bool MainWindow::autopilot_tunnel_ok(const std::shared_ptr<Configs::Profile>& ent, QString& error, int& latency) {
    auto url = Configs::dataManager->settingsRepo->test_latency_url.trimmed();
    if (url.isEmpty()) url = "http://cp.cloudflare.com/";

    // Preferred check: go through the local mixed inbound, which is the exact path the system
    // proxy points browsers at. This catches failures the core's internal test cannot see -
    // a wedged inbound, a listener that died, an inbound bound to the wrong address.
    if (!Configs::dataManager->settingsRepo->disable_mixed_inbound) {
        QElapsedTimer timer;
        timer.start();
        if (NetworkRequestHelper::ProbeThroughInbound(url, Configs::dataManager->settingsRepo->url_test_timeout_ms + 2000)) {
            latency = static_cast<int>(timer.elapsed());
            error.clear();
            return true;
        }
        error = tr("no response through the local inbound");
        // Fall through to the core check so we can tell "inbound broken" from "server down".
    }

    QString coreError;
    int coreLatency = 0;
    if (healthCheckCurrentProfile(ent, coreError, coreLatency)) {
        if (Configs::dataManager->settingsRepo->disable_mixed_inbound) {
            latency = coreLatency;
            error.clear();
            return true;
        }
        // The core reaches the internet but the inbound does not serve it: restarting the
        // profile rebuilds the inbound, which is what the caller does on a failure.
        error = tr("core is healthy but the local inbound does not serve traffic");
        return false;
    }

    error = coreError.isEmpty() ? error : coreError;
    latency = coreLatency;
    return false;
}

void MainWindow::autopilot_reschedule_watchdog(bool failed) {
    const auto* settings = Configs::dataManager->settingsRepo.get();
    int base = settings->autopilot_watchdog_secs;
    if (base < kMinWatchdogSecs) base = kMinWatchdogSecs;
    int cap = settings->autopilot_watchdog_max_secs;
    if (cap < base) cap = base;

    const int previous = autopilotBackoffSecs;
    if (!failed) {
        autopilotBackoffSecs = base;
    } else {
        autopilotBackoffSecs = autopilotBackoffSecs <= 0 ? base : std::min(autopilotBackoffSecs * 2, cap);
    }
    if (autopilotBackoffSecs == previous) return;

    const int secs = autopilotBackoffSecs;
    runOnUiThread([=, this] {
        if (autopilotWatchdog) autopilotWatchdog->start(secs * 1000);
    });
    if (failed) MW_show_log("[Autopilot] " + tr("Next connection check in %1 s.").arg(secs));
}

void MainWindow::autopilot_tick() {
    auto* settings = Configs::dataManager->settingsRepo.get();
    if (!settings->autopilot_enabled || settings->prepare_exit) return;

    bool expected = false;
    if (!autopilotBusy.compare_exchange_strong(expected, true)) return;

    runOnNewThread([this] {
        auto* settings = Configs::dataManager->settingsRepo.get();
        auto release = [this] { autopilotBusy.store(false); };

        if (settings->prepare_exit) { release(); return; }

        // Expire wedged latches before anything reads them. A bootstrap flag that outlives
        // its batch would gate the watchdog off permanently, and no other path clears it.
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (const qint64 armed = autopilotBootstrapArmedMs.load();
            armed > 0 && nowMs - armed > kLatchDeadlineMs) {
            if (autopilotBootstrapping.exchange(false)) {
                MW_show_log("[Autopilot] " + tr("Bootstrap state was stuck; clearing it and resuming supervision."));
            }
            autopilotBootstrapArmedMs.store(0);
        }
        if (const qint64 armed = autopilotRouteResolvingMs.load();
            armed > 0 && nowMs - armed > kLatchDeadlineMs) {
            autopilotRouteResolving.store(false);
            autopilotRouteResolvingMs.store(0);
        }
        // Consume a reset requested by the reachability handler (see autopilot_arm_timers).
        if (autopilotResetTriedIds.exchange(false)) {
            autopilotTriedIds.clear();
        }

        // A latch with no batch behind it is stale by definition.
        if (autopilotBootstrapping.load() && speedtestRunning.tryLock()) {
            speedtestRunning.unlock();
            autopilotBootstrapping.store(false);
            autopilotBootstrapArmedMs.store(0);
        }

        // 1. The mandated route profile gates everything else.
        if (!autopilot_route_ready() && autopilot_resolve_route(true) < 0) {
            autopilot_notice(tr("Route profile \"%1\" is not available yet; not connecting.")
                .arg(settings->autopilot_route_name));
            autopilot_reschedule_watchdog(true);
            release();
            return;
        }

        // 2. Modes may have drifted (settings dialog, a core restart). System proxy is
        //    re-armed; a manual TUN toggle is left alone until the next launch.
        runOnUiThread([this] { autopilot_enforce_modes(false); }, true);

        // 3. The core itself must be up before anything can be started.
        if (!settings->core_running) {
            // A cold boot with real-time AV scanning can take seconds to get the core
            // connected. The very first tick is fired directly from autopilot_start, so
            // without a grace period it can terminate a core that was about to come up -
            // and then do it again on every tick, since this branch used to skip the backoff.
            qint64 sinceStart = -1;
            {
                QMutexLocker lock(&coreProcessMutex);
                if (core_process != nullptr) sinceStart = core_process->MsSinceStart();
            }
            if (sinceStart >= 0 && sinceStart < kCoreBootGraceMs) {
                autopilot_notice(tr("Core is still starting; giving it a moment."));
                autopilot_reschedule_watchdog(true);
                release();
                return;
            }
            autopilot_notice(tr("Core is not up, restarting it..."));
            runOnThread([this] {
                QMutexLocker lock(&coreProcessMutex);
                if (core_process == nullptr) return;
                // It can have connected while this job sat in the DS_cores queue.
                if (Configs::dataManager->settingsRepo->core_running) return;
                core_process->start_profile_when_core_is_up = Configs::dataManager->settingsRepo->remember_id;
                core_process->Restart();
            }, DS_cores);
            autopilot_reschedule_watchdog(true);
            release();
            return;
        }

        // A bootstrap test is already driving the connection; don't fight it.
        if (autopilotBootstrapping.load()) { release(); return; }

        // profile_start runs its own health-check-and-walk loop (auto_switch_enabled is forced
        // on). While it holds mu_starting it is already working through candidates faster than
        // this timer could, so piling a second decision on top only causes thrash.
        if (!mu_starting.tryLock()) {
            release();
            return;
        }
        mu_starting.unlock();

        auto group = autopilot_group();

        // 4. Disconnected: pick the best remaining candidate and go.
        if (running == nullptr) {
            if (group == nullptr) {
                autopilot_notice(tr("Disconnected and no usable group; retrying later."));
                autopilot_reschedule_watchdog(true);
                release();
                return;
            }
            // Probes deliberately do NOT veto the attempt (see logDirectNetState): refusing to
            // try left a jammed-site machine permanently disconnected even though starting the
            // same server by hand worked. Trying is the only honest connectivity test here.
            logDirectNetState();

            // The startup chain has a single call site for the bootstrap and it can return
            // early (route download failed, core still booting). Without this, a launch that
            // took that branch would never cold-start: no first-server-that-answers, and no
            // startup subscription refresh for the whole session.
            if (!autopilotBootstrapDone.load()) {
                runOnUiThread([this] { autopilot_bootstrap(); });
                autopilot_reschedule_watchdog(true);
                release();
                return;
            }

            autopilot_mark_and_list_profiles(group);
            auto target = autopilot_pick_target(group, autopilotTriedIds);
            if (target == nullptr) {
                // Every candidate has been tried since the last success: start over rather
                // than staying offline, and re-measure so the ranking can recover.
                autopilotTriedIds.clear();
                target = autopilot_pick_target(group, autopilotTriedIds);
            }
            if (target == nullptr) {
                // Normal state on a fresh install with no subscription yet, so say it once
                // and stay quiet until something actually changes.
                autopilot_notice(tr("Group \"%1\" has no server yet - add a subscription and it will connect on its own.")
                    .arg(group->name));
                autopilot_reschedule_watchdog(true);
                release();
                return;
            }
            const int id = target->id;
            autopilotTriedIds.insert(id);
            autopilot_clear_notice();
            MW_show_log("[Autopilot] " + tr("Not connected, starting %1").arg(target->outbound->DisplayTypeAndName()));
            runOnUiThread([=, this] { profile_start(id, true); });
            // Still unproven: keep backing off so a server list that cannot connect at all
            // does not mean a start attempt every 30 s forever. A successful check resets it.
            autopilot_reschedule_watchdog(true);
            release();
            return;
        }

        // 5. Connected: verify the live tunnel actually carries traffic, the way a browser does.
        auto current = running; // may be cleared by a stop between the check above and here
        if (current == nullptr) { release(); return; }

        // A subscription refresh drops vanished servers from the group but deliberately spares
        // the running one from deletion (BatchDeleteProfiles honours allow_stopping_active_profile).
        // The result is a live connection to a server the provider no longer publishes, which
        // nothing else would ever move us off. Treat "orphaned from its group" as a reason to
        // migrate at the next opportunity.
        if (group != nullptr && !group->HasProfile(current->id)) {
            auto replacement = autopilot_pick_target(group, QSet<int>{});
            if (replacement != nullptr && replacement->id != current->id) {
                MW_show_log("[Autopilot] " + tr("Current server is no longer in the subscription; moving to %1")
                    .arg(replacement->outbound->DisplayTypeAndName()));
                const int id = replacement->id;
                runOnUiThread([=, this] { profile_start(id, true); });
                autopilot_reschedule_watchdog(false);
                release();
                return;
            }
        }

        QString error;
        int latency = 0;
        if (autopilot_tunnel_ok(current, error, latency)) {
            if (autopilotHealthFailures.exchange(0) > 0) {
                MW_show_log("[Autopilot] " + tr("Connection recovered (%1 ms).").arg(latency));
            }
            autopilotOfflineLatched.store(false);
            autopilotTriedIds.clear();
            autopilot_clear_notice();
            if (latency > 0 && current->latency != latency) {
                current->latency = latency;
                Configs::dataManager->profilesRepo->Save(current);
                refreshProfileAfterTest(current->id);
            }
            autopilot_reschedule_watchdog(false);
            release();
            return;
        }

        // The probes used to suppress this failure whenever they saw no direct internet, so a
        // plain outage would not de-rank innocent servers. On a selectively jammed site they
        // see "no internet" around the clock, which turned that suppression into "never fail
        // over from a dead server". Probes only annotate the log now; the failure counts, and
        // the walk decides by actually trying the next candidates.
        logDirectNetState();

        const int failures = autopilotHealthFailures.fetch_add(1) + 1;
        int allowed = settings->autopilot_health_failures;
        if (allowed < 1) allowed = 1;
        MW_show_log("[Autopilot] " + tr("Health check %1/%2 failed for %3: %4")
            .arg(failures).arg(allowed).arg(current->outbound->DisplayTypeAndName(), error));
        if (failures < allowed) { autopilot_reschedule_watchdog(true); release(); return; }

        autopilotHealthFailures.store(0);
        autopilotTriedIds.insert(current->id);
        // Drop its measurement so the ranking stops preferring a server that just failed.
        resetAutoSwitchSpeedMeasurement(current);

        auto next = autopilot_pick_target(group, autopilotTriedIds);
        const int id = next != nullptr ? next->id : current->id;
        if (next != nullptr) {
            autopilotTriedIds.insert(id);
            MW_show_log("[Autopilot] " + tr("Switching to %1").arg(next->outbound->DisplayTypeAndName()));
        } else {
            autopilotTriedIds.clear();
            MW_show_log("[Autopilot] " + tr("No alternative server; restarting the current one."));
        }
        runOnUiThread([=, this] { profile_start(id, true); });
        release();
    });
}

void MainWindow::autopilot_arm_timers() {
    auto* settings = Configs::dataManager->settingsRepo.get();

    int watchdogSecs = settings->autopilot_watchdog_secs;
    if (watchdogSecs < kMinWatchdogSecs) watchdogSecs = kMinWatchdogSecs;
    if (autopilotWatchdog == nullptr) {
        autopilotWatchdog = new QTimer(this);
        connect(autopilotWatchdog, &QTimer::timeout, this, [this] { autopilot_tick(); });
    }
    autopilotBackoffSecs = watchdogSecs;
    autopilotWatchdog->start(watchdogSecs * 1000);

    // The reachability watch that used to live here is now armed from the constructor by
    // arm_network_watch(), so it also works with autopilot off.

    if (autopilotAppUpdate == nullptr) {
        autopilotAppUpdate = new QTimer(this);
        connect(autopilotAppUpdate, &QTimer::timeout, this, [this] {
            runOnNewThread([this] { CheckUpdate(true); });
        });
    }
    autopilotAppUpdate->stop();
    if (settings->autopilot_app_update_mins > 0) {
        int mins = settings->autopilot_app_update_mins;
        if (mins < kMinAppUpdateMins) mins = kMinAppUpdateMins;
        autopilotAppUpdate->start(mins * 60 * 1000);
        setTimeout([this] { runOnNewThread([this] { CheckUpdate(true); }); }, this, kFirstAppUpdateDelayMs);
        MW_show_log("[Autopilot] " + tr("Checking for application updates every %1 min.").arg(mins));
    }
}

bool MainWindow::retest_group_latency(const QString& reason) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 previous = reachabilityRetestMs.load();
    if (previous != 0 && now - previous < kReconnectRetestMinMs) return false;

    // Prefer the running profile's group, then the visible one - same rule the periodic speed
    // test uses, so both refresh the same set and cannot disagree about what is current.
    std::shared_ptr<Configs::Group> group;
    if (running != nullptr) group = Configs::dataManager->groupsRepo->GetGroup(running->gid);
    if (group == nullptr) group = Configs::dataManager->groupsRepo->CurrentGroup();
    if (group == nullptr || group->archive) return false;

    // The auto-switch set is the one the ranking actually reads; when the user never picked
    // any, everything in the group is fair game.
    auto profileIDs = group->AutoSwitchProfiles();
    if (profileIDs.isEmpty()) profileIDs = group->Profiles();
    if (profileIDs.isEmpty()) return false;

    reachabilityRetestMs.store(now);
    MW_show_log(tr("%1 - re-measuring latency for group: %2").arg(reason, group->name));
    // Latency only: a bandwidth test would saturate a link the user just got back.
    urltest_current_group(profileIDs, true);
    return true;
}

void MainWindow::arm_network_watch() {
    if (!QNetworkInformation::loadBackendByFeatures(QNetworkInformation::Feature::Reachability)) {
        MW_show_log("[Warn] " + tr("No network reachability backend; outages will only be noticed by polling."));
        return;
    }
    auto* info = QNetworkInformation::instance();
    if (info == nullptr) return;

    // Seed from the current state so a machine that starts up offline is not treated as online
    // until the first transition.
    const auto initial = info->reachability();
    networkOffline.store(initial != QNetworkInformation::Reachability::Online &&
                         initial != QNetworkInformation::Reachability::Unknown);

    // Resume from sleep, a Wi-Fi change and a cable being plugged back in all surface here,
    // which is the difference between reacting in a second and waiting out a whole interval.
    connect(info, &QNetworkInformation::reachabilityChanged, this,
            [this](QNetworkInformation::Reachability reachability) {
                // Unknown means the backend cannot tell, not that the machine is offline.
                // Latching on it would freeze every periodic measurement indefinitely.
                if (reachability == QNetworkInformation::Reachability::Unknown) return;

                const bool online = reachability == QNetworkInformation::Reachability::Online;
                if (!online) {
                    if (!networkOffline.exchange(true)) {
                        MW_show_log(tr("Network went down - periodic tests are paused so the last known results survive."));
                        // The watchdog polls for this; telling it now saves up to a full interval
                        // of de-ranking servers that are perfectly fine.
                        if (Configs::dataManager->settingsRepo->autopilot_enabled) {
                            autopilotOfflineLatched.store(true);
                        }
                    }
                    return;
                }

                networkOffline.store(false);

                // Unconditional: after an outage every reading in the table predates it, and
                // nothing in the schema records when a measurement was taken, so the only way
                // not to present stale numbers as current is to replace them.
                retest_group_latency(tr("Network is back"));

                if (!Configs::dataManager->settingsRepo->autopilot_enabled) return;

                MW_show_log("[Autopilot] " + tr("Network came back - checking the connection now."));
                autopilotOfflineLatched.store(false);
                // Servers "tried" while the machine had no network were never really given a
                // chance. Ask the tick to reset the set rather than touching it here - it is
                // owned by the tick worker, which may be mid-run.
                autopilotResetTriedIds.store(true);
                autopilotHealthFailures.store(0);
                autopilot_reschedule_watchdog(false); // drop any backoff, react immediately
                autopilot_tick();
                // A refresh attempted while offline achieved nothing, and the next scheduled
                // one is up to 30 minutes away. Redo it now.
                if (!autopilotSubscriptionsRefreshed.load() && !UI_update_all_groups_IsRunning()) {
                    MW_show_log("[Autopilot] " + tr("Retrying the subscription refresh that failed while offline."));
                    UI_update_all_groups(false, [this] {
                        autopilotSubscriptionsRefreshed.store(true);
                        runOnUiThread([this] { autopilot_bootstrap(); });
                    });
                }
            });
}

void MainWindow::autopilot_start() {
    auto* settings = Configs::dataManager->settingsRepo.get();
    if (!settings->autopilot_enabled) return;

    MW_show_log("[Autopilot] " + tr("Managed mode: system proxy only, route profile \"%1\", always connected.")
        .arg(settings->autopilot_route_name));

    autopilot_enforce_modes(true);
    autopilot_enforce_subscriptions();
    autopilot_arm_timers();

    runOnNewThread([this] {
        autopilot_enforce_autorun();

        // The route profile is required to CONNECT, but it is not required to refresh
        // subscriptions or to schedule the bootstrap. Chaining everything behind it meant a
        // single failed download - e.g. a reboot where the network stack has no address yet,
        // which the logon-trigger autostart makes the normal case - skipped the startup
        // refresh and the cold-start batch for the entire session. profile_start's gate
        // already refuses to connect with the wrong route, so nothing is protected by
        // stopping here; just log it and carry on.
        if (autopilot_resolve_route(true) < 0) {
            MW_show_log("[Autopilot] " + tr("Could not prepare the route profile yet; the watchdog will keep retrying."));
        } else {
            // Upstream rule lists drift; top the local copy up while nothing is connected yet.
            autopilot_refresh_route_rules();
            // Gate is open: get a connection up now rather than waiting out the refresh below.
            autopilot_tick();
        }

        // "Always keep the subscription fresh": pull every subscription group on every
        // launch (ignoring per-group skip flags), then bootstrap off the fresh list.
        MW_show_log("[Autopilot] " + tr("Refreshing all subscriptions..."));
        runOnUiThread([this] {
            UI_update_all_groups(false, [this] {
                autopilotSubscriptionsRefreshed.store(true);
                runOnUiThread([this] { autopilot_bootstrap(); });
            });
        });
    });
}

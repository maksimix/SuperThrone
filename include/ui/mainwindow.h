#pragma once

#include <QMainWindow>
#include <include/global/HTTPRequestHelper.hpp>
#ifndef Q_MOC_RUN
#include <core/server/gen/libcore.pb.h>
#endif

#include "include/global/Configs.hpp"
#include "include/stats/connections/connectionLister.hpp"
#include "3rdparty/qv2ray/v2/ui/widgets/speedchart/SpeedWidget.hpp"
#include "include/database/entities/Profile.h"
#ifdef Q_OS_LINUX
#include <QtDBus>
#endif

#ifndef MW_INTERFACE

#include <QKeyEvent>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QQueue>
#include <QWaitCondition>
#include <QProcess>
#include <QTextDocument>
#include <QShortcut>
#include <QCheckBox>
#include <QSemaphore>
#include <QMutex>
#include <QSet>
#include <QThreadPool>
#include <QLocalServer>
#include <QLocalSocket>

#include "group/GroupSort.hpp"
#include "include/global/GuiUtils.hpp"
#include "include/ui/utils/DataViewHtmlGenerator.h"
#include "include/ui/utils/ProfilesTableModel.h"
#include "ui_mainwindow.h"

#endif

namespace Configs_sys {
    class CoreProcess;
}

namespace Configs {
    class Group;
    class RouteRule;
}

QT_BEGIN_NAMESPACE
namespace Ui {
    class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

    ~MainWindow() override;

    void prepare_exit();

    void refresh_proxy_list(const QList<int> &ids = {}, bool mayNeedReset = false);

    void show_group(int gid);

    void refresh_groups();

    void refresh_status(const QString &traffic_update = "");

    void update_traffic_graph(int proxyDl, int proxyUp, int directDl, int directUp);

    // silent: suppress the modal "another profile is starting/BuildConfig failed" popups so
    // unattended (autopilot) starts never block on a dialog. Errors still go to the log.
    void profile_start(int _id = -1, bool silent = false);

    void profile_stop(bool crash = false, bool block = false, bool manual = false);

    void set_spmode_system_proxy(bool enable, bool save = true);

    void toggle_system_proxy();

    void set_spmode_vpn(bool enable, bool save = true);

    bool get_elevated_permissions(int reason = 3);

    void start_select_mode(QObject *context, const std::function<void(int)> &callback);

    void RegisterHotkey(bool unregister);

    bool StopVPNProcess();

    void UpdateConnectionList(const QMap<QString, Stats::ConnectionMetadata>& toUpdate, const QMap<QString, Stats::ConnectionMetadata>& toAdd);

    void UpdateConnectionListWithRecreate(const QList<Stats::ConnectionMetadata>& connections);

    void UpdateDataView(bool force = false);

    void setDownloadReport(const DownloadProgressReport& report, bool show);

    // Autopilot (unattended always-connected mode). Implemented in mainwindow_autopilot.cpp.

    // Runs the whole managed startup scenario once, from the MainWindow constructor:
    // enforce the mandatory route profile + system-proxy-only, keep autostart on, refresh
    // every subscription, then bootstrap a connection and arm the keep-alive watchdog.
    void autopilot_start();

    // True when the mandated route profile is the active one. Nothing may connect otherwise.
    bool autopilot_route_ready();

    // True while a stop is only a step towards an immediate reconnect, so the OS proxy must
    // stay armed and traffic must fail closed rather than leak direct. False on shutdown,
    // when the user disabled system proxy, and when autopilot or fail-closed is off.
    bool autopilot_keep_proxy_armed() const;

    // True when routeId is the mandated profile (or autopilot is off). Used to stop the UI
    // from selecting a route the gate would then refuse to connect through.
    bool autopilot_route_allows(int routeId) const;

    // Called from the speed-test result path for every profile that finished. During the
    // first-run bootstrap this connects to the first usable server without waiting for the
    // rest of the batch. Safe to call from worker threads.
    void autopilot_on_test_result(int profileId);

signals:

    void profile_selected(int id);

public slots:

    void on_commitDataRequest();

    void on_menu_exit_triggered();

#ifndef MW_INTERFACE

private slots:

    void on_masterLogBrowser_customContextMenuRequested(const QPoint &pos);

    void on_menu_basic_settings_triggered();

    void on_menu_routing_settings_triggered();

    void on_menu_vpn_settings_triggered();

    void on_menu_hotkey_settings_triggered();

    void on_menu_add_from_input_triggered();

    void on_menu_add_from_clipboard_triggered();

    void on_menu_clone_triggered();

    void on_menu_delete_repeat_triggered();

    void on_menu_delete_triggered();

    void on_menu_reset_traffic_triggered();

    void on_menu_copy_links_triggered();

    void on_menu_copy_links_nkr_triggered();

    void on_menu_export_config_triggered();

    void display_qr_link(bool nkrFormat = false);

    void on_menu_scan_qr_triggered();

    void on_menu_clear_test_result_triggered();

    void on_menu_manage_groups_triggered();

    void on_menu_select_all_triggered();

    void on_menu_remove_unavailable_triggered();

    void on_menu_remove_invalid_triggered();

    void on_menu_resolve_selected_triggered();

    void on_menu_resolve_domain_triggered();

    void on_menu_update_subscription_triggered();

    void on_profilesTableView_doubleClicked(const QModelIndex &index);

    void on_profilesTableView_customContextMenuRequested(const QPoint &pos);

    void on_tabWidget_currentChanged(int index);

    void on_tabWidget_customContextMenuRequested(const QPoint& p);

private:
    Ui::MainWindow *ui;
    ProfilesTableModel *profilesTableModel = nullptr;
    QSystemTrayIcon *tray;
    QMenu *trayServerMenu = nullptr;
    int trayServerPage = 0;
    QShortcut *shortcut_esc = new QShortcut(QKeySequence::Cancel, this);
    //
    QThreadPool *parallelCoreCallPool = new QThreadPool(this);
    // Separate pool so a wide group speed test cannot starve url/ip test batches.
    QThreadPool *speedtestPool = new QThreadPool(this);
    std::atomic<bool> stopSpeedtest = false;
    QMutex speedtestRunning;
    std::atomic<bool> currentUnderTest = false;
    // >1 while a group speed test is fanned out over speedtestPool. The per-call progress
    // poller reads a single core-wide "current result" slot, so it would misattribute
    // readings between concurrent tests; it is only armed when the batch is serial.
    std::atomic<int> speedtestFanout = 1;
    //
    // Network reachability watch. Armed unconditionally, independent of autopilot: the OS
    // telling us the link died is the only cheap way to stop presenting measurements taken
    // before an outage as if they were current.
    std::atomic<bool> networkOffline = false;          // OS reports no route to the internet
    std::atomic<qint64> reachabilityRetestMs = 0;      // throttles the reconnect latency re-test
    //
    // Autopilot state (see mainwindow_autopilot.cpp)
    QTimer *autopilotWatchdog = nullptr;
    QTimer *autopilotAppUpdate = nullptr;
    std::atomic<bool> autopilotBootstrapping = false;  // a bootstrap speed test is in flight
    std::atomic<bool> autopilotBootstrapConnected = false; // it already grabbed a server
    std::atomic<int> autopilotHealthFailures = 0;
    std::atomic<bool> autopilotBusy = false;           // a watchdog tick is still working
    std::atomic<bool> autopilotRouteResolving = false; // route-profile download in flight
    QSet<int> autopilotTriedIds;                       // candidates the watchdog already tried
    QString autopilotLastNotice;                       // dedupes the watchdog's idle reasons
    QMutex autopilotNoticeMutex;
    int autopilotBackoffSecs = 0;                      // current watchdog interval; 0 = base
    std::atomic<bool> autopilotOfflineLatched = false; // machine has no connectivity at all
    int autopilotTestDeferrals = 0;                    // periodic tests skipped for a busy link
    // Wall-clock deadlines. Any latch whose clear lives in a callback can be wedged by a path
    // that skips the callback, so every latch also expires on its own.
    std::atomic<qint64> autopilotBootstrapArmedMs = 0;
    std::atomic<qint64> autopilotRouteResolvingMs = 0;
    // autopilot_bootstrap has exactly one caller on the startup path; if that path returns
    // early (route download failed, core not up yet) nothing else would ever run it, so the
    // watchdog re-invokes it while this is false.
    std::atomic<bool> autopilotBootstrapDone = false;
    // A startup refresh that ran while the machine was offline achieved nothing; the
    // reachability handler re-runs it rather than waiting out the 30-minute timer.
    std::atomic<bool> autopilotSubscriptionsRefreshed = false;
    // Set by the network-reachability handler, consumed by the tick worker that owns
    // autopilotTriedIds, so the set is never touched from two threads at once.
    std::atomic<bool> autopilotResetTriedIds = false;
    //
    Configs_sys::CoreProcess *core_process = nullptr;
    QMutex coreProcessMutex; // serializes core_process init (DS_cores) vs IPC newConnection (UI)
    QLocalServer *core_server = nullptr;
    bool rpc_started = false;
    QMutex defaultClientMutex;
    qint64 vpn_pid = 0;
    //
    QTextDocument *qvLogDocument = new QTextDocument(this);
    //
    QString title_error;
    int icon_status = -1;
    std::shared_ptr<Configs::Profile> running;
    // When the live profile came up. Drives the auto-switch dwell time so a marginally
    // faster peer cannot bounce the user off a server that just connected.
    std::atomic<qint64> runningSinceMs = 0;
    QString traffic_update_cache;
    qint64 last_test_time = 0;
    //
    bool select_mode = false;
    QMutex mu_starting;
    QMutex mu_stopping;
    QMutex mu_exit;
    int exit_reason = 0;
    //
    QMutex mu_download_update;
    //
    QMutex connectionListMu;
    //
    int toolTipID;
    //
    SpeedWidget *speedChartWidget;
    //
    // for data view
    QDateTime lastUpdated = QDateTime::currentDateTime();
    DataViewHtmlGenerator dataViewHtmlGenerator_;

    // shortcuts
    QList<QShortcut*> hiddenMenuShortcuts;

    QStringList remoteRouteProfiles;
    QMutex mu_remoteRouteProfiles;

    // search
    bool searchEnabled = false;
    QString addressFilterString;
    QString nameFilterString;
    QString typeFilterString;
    QString countryFilterString;

    // log
    QStringList includeKeywords;
    QStringList excludeKeywords;
    QRegularExpression includeCombined;
    QRegularExpression excludeCombined;
    QMutex logMutex;
    QQueue<QString> logQueue;
    QWaitCondition logWaiter;

    void append_log(const QString &log);

    void log_process_loop();

    bool should_print_log(const QString &log);

    void updateLogFilterFields();

    QList<int> filterProfilesList(const QList<int>& profileIDs);

    QList<int> get_now_selected_list();

    QList<int> get_selected_or_group();

    void set_system_proxy(bool mustDisable);

    void saveProfileFocusState();

    void restoreProfileFocusState();

    void clearUnavailableProfiles(bool confirm = true, QList<int> profileIDs = {});

    void dialog_message_impl(MwMessage cmd, const QStringList &args);

    void handle_deeplink_impl(const QString &url);

    void handle_addsub(const QString &url, const QString &name, bool autoUpdate);

    // Routes user-supplied text: throne:// links go to the deeplink handler, the
    // rest to the subscription/profile importer.
    void import_or_handle_deeplink(const QString &text);

    void refresh_proxy_list_column_size();

    void refresh_proxy_list_impl(const QList<int> &ids = {}, bool mayNeedReset = false);

    void refresh_proxy_list_impl_refresh_data(const QList<int>& ids = {}, bool mayNeedReset = false);

    bool sortGroupUsingSavedPreference(const std::shared_ptr<Configs::Group>& group, bool waitForLock = false);

    void refreshProfileAfterTest(int profileId);

    void updateProfileSortIndicator(const std::shared_ptr<Configs::Group>& group);

    void updateAutoSwitchSelectionUi();

    void parseQrImage(const QPixmap *image);

    void keyPressEvent(QKeyEvent *event) override;

    void closeEvent(QCloseEvent *event) override;

    void changeEvent(QEvent *event) override;

    void resizeEvent(QResizeEvent *event) override;

    void dragEnterEvent(QDragEnterEvent *event);

    void dropEvent(QDropEvent* event) override;

    void applyLogBrowserFont();

    // Debounced refresh_proxy_list trigger for font/theme/resize events.
    QTimer *m_proxyListRefreshDebounce = nullptr;
    bool m_applyingProfileColumnWidths = false;
    void scheduleProxyListRefresh();

    //

    void HotkeyEvent(const QString &key);

    void RegisterHiddenMenuShortcuts(bool unregister = false);

    void setActionsData();

    QList<QAction*> getActionsForShortcut();

    void loadShortcuts();

    // rpc

    void setup_rpc(QLocalSocket *socket);

    bool verify_core_pid(QLocalSocket *socket);

    // silentIfBusy: skip quietly instead of popping a warning when a test is already running,
    // so background callers (the reconnect re-measure) cannot throw modal dialogs at the user.
    void urltest_current_group(const QList<int>& profileIDs, bool silentIfBusy = false);

    void iptest_current_group(const QList<int>& profileIDs);

    void stopTests();

    void runURLTest(const QString& config, const QString& xrayConfig, bool useDefault, const QStringList& outboundTags, const QMap<QString, int>& tag2entID, int entID = -1);

    void runIPTest(const QString& config, const QString& xrayConfig, bool useDefault, const QStringList& outboundTags, const QMap<QString, int>& tag2entID, int entID = -1);

    void url_test_current();

    bool healthCheckCurrentProfile(const std::shared_ptr<Configs::Profile>& ent, QString& error, int& latency);

    // Highest download*upload profile among selected Auto servers, excluding tried IDs.
    std::shared_ptr<Configs::Profile> selectAutoSwitchCandidate(const std::shared_ptr<Configs::Group>& group, const QSet<int>& triedIds) const;

    // Prevent a failed candidate from being selected again until its next speed test.
    void resetAutoSwitchSpeedMeasurement(const std::shared_ptr<Configs::Profile>& ent);

    // Product of download and upload speeds from the last test; 0 if the result is unusable.
    long double profileSpeedProduct(const std::shared_ptr<Configs::Profile>& ent) const;

    // Periodic timer target: speed-test the running (or current) group, then evaluate a switch.
    void autoSpeedTestAndSwitch();

    // If auto-switch is enabled, switch to an eligible peer whose download*upload product
    // beats the running server by more than auto_switch_speed_threshold percent.
    //
    // afterBootstrap: skip the dwell-time and good-enough damping. The cold start
    // deliberately grabs the FIRST server that answers so the user is online immediately;
    // that pick is provisional and must be allowed to settle onto the properly ranked one
    // straight away. Every other caller is optimisation and gets the full damping.
    void autoSwitchBySpeed(bool afterBootstrap = false);

    // onFinished runs on the UI thread once the batch ends, with completed=false when it was
    // cancelled. It MUST run on both paths: it is where callers release their state, and a
    // callback that a cancel can skip is a latch that wedges forever.
    // Returns false when the batch was not started (nothing to test, or another test is
    // still running); only then does onFinished never run.
    bool speedtest_current_group(const QList<int>& profileIDs, bool testCurrent = false,
                                 std::function<void(bool completed)> onFinished = {}, bool silentIfBusy = false);

    void runSpeedTest(const QString& config, const QString& xrayConfig, bool useDefault, bool testCurrent, const QStringList& outboundTags, const QMap<QString, int>& tag2entID, int entID = -1);

    bool set_system_dns(bool set, bool save_set = true);

    // silent: no dialogs at all - resolve, download and install the update unattended,
    // then restart the app. Used by the periodic autopilot update check.
    void CheckUpdate(bool silent = false);

    // autopilot internals
    // resetTun: also turn TUN off if it is currently up. Done once at startup so a
    // remembered/flagged TUN state can never survive a launch; the watchdog passes false
    // so it re-asserts system proxy without fighting a deliberate manual toggle.
    // Logs a steady-state reason ("nothing to connect to yet") only when it changes, so the
    // watchdog does not repeat the same line every tick on an idle/unconfigured install.
    void autopilot_notice(const QString& message);
    // Clears the dedupe memory so the next notice is logged even if the text repeats.
    void autopilot_clear_notice();
    void autopilot_enforce_modes(bool resetTun);
    void autopilot_enforce_autorun();
    void autopilot_enforce_subscriptions();
    int  autopilot_resolve_route(bool allowDownload);
    // Fetches and parses the remote route-rule list; stamps autopilot_route_updated_at on
    // success. Empty result means the fetch or the parse failed (already logged).
    QList<std::shared_ptr<Configs::RouteRule>> autopilot_download_route_rules(const QString& remote);
    // Maps a configured route-profile name onto the real, case-sensitive file name published
    // in the routeprofiles repo. Empty when the repo tree is unreachable or has no match.
    QString autopilot_resolve_remote_name(const QString& wanted);
    // Re-pulls the rules of an existing mandated route profile when the local copy has aged
    // past autopilot_route_refresh_days. Startup only, so a live session is never disturbed.
    void autopilot_refresh_route_rules();
    void autopilot_bootstrap();
    void autopilot_tick();
    void autopilot_arm_timers();
    // Subscribes to OS reachability changes. Called once from the constructor regardless of
    // autopilot, because a stale latency reading is misleading in manual mode too. The
    // autopilot-specific reactions inside stay gated on autopilot_enabled.
    void arm_network_watch();
    // Silently re-measures latency for the group in view, throttled so a flapping link cannot
    // queue a test per transition. Returns false when it was throttled or had nothing to test.
    bool retest_group_latency(const QString& reason);
    // Verifies the live tunnel the way a browser would: through the local mixed inbound.
    // Falls back to the core's own test RPC when the inbound is unavailable.
    bool autopilot_tunnel_ok(const std::shared_ptr<Configs::Profile>& ent, QString& error, int& latency);
    // True when the machine itself has no connectivity, so a failed health check says nothing
    // about the server and must not cost it its measurement or trigger a switch.
    bool autopilot_offline() const;
    // Re-arms the watchdog with the current backoff step (reset on success, grows on failure).
    void autopilot_reschedule_watchdog(bool failed);
    std::shared_ptr<Configs::Group> autopilot_group() const;
    // Also (re-)marks the whole group as auto-switch candidates, which is what the
    // ranking and the periodic test iterate over.
    QList<int> autopilot_mark_and_list_profiles(const std::shared_ptr<Configs::Group>& group);
    std::shared_ptr<Configs::Profile> autopilot_pick_target(const std::shared_ptr<Configs::Group>& group,
                                                           const QSet<int>& triedIds) const;

    void setupConnectionList();

    void querySpeedtest(const QMap<QString, int>& tag2entID, bool testCurrent, int entID = -1);

    void queryCountryTest(const QMap<QString, int>& tag2entID, bool testCurrent, int entID = -1);

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;

#endif // MW_INTERFACE
};

inline MainWindow *GetMainWindow() {
    return (MainWindow *) mainwindow;
}

void UI_InitMainWindow();

#ifdef Q_OS_LINUX
/*
 * Proxy class for interface org.freedesktop.portal.Request
 */
class OrgFreedesktopPortalRequestInterface : public QDBusAbstractInterface
{
    Q_OBJECT
public:
    OrgFreedesktopPortalRequestInterface(const QString& service,
                                         const QString& path,
                                         const QDBusConnection& connection,
                                         QObject* parent = nullptr);

    ~OrgFreedesktopPortalRequestInterface();

public Q_SLOTS:
    inline QDBusPendingReply<> Close()
    {
        QList<QVariant> argumentList;
        return asyncCallWithArgumentList(QStringLiteral("Close"), argumentList);
    }

Q_SIGNALS: // SIGNALS
    void Response(uint response, QVariantMap results);
};

namespace org {
namespace freedesktop {
namespace portal {
typedef ::OrgFreedesktopPortalRequestInterface Request;
}
}
}
#endif

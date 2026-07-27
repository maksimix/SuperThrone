#pragma once

#include <memory>
#include <QAtomicInteger>
#include <QDateTime>
#include <QElapsedTimer>
#include <QProcess>

namespace Configs_sys {
    class CoreProcess : public QProcess
    {
    public:
        QString tag;
        QString program;
        QStringList arguments;

        ~CoreProcess();

        // start & kill is one time

        void Start();

        void Kill();

        CoreProcess(const QString &core_path, const QString &socketName, bool debugMode);

        void Restart();

        // Milliseconds since the last Start(), or -1 if it was never started. Lets callers
        // give a cold-booting core time to connect instead of killing it mid-launch.
        [[nodiscard]] qint64 MsSinceStart() const;

        int start_profile_when_core_is_up = -1;

    private:
        QString m_socketName;
        bool m_debugMode = false;
        bool show_stderr = false;
        bool failed_to_start = false;
        bool restarting = false;

        QElapsedTimer coreRestartTimer;
        // Read by the autopilot watchdog from another thread.
        QAtomicInteger<qint64> startedAtMs = 0;

    protected:
        bool started = false;
        bool crashed = false;
    };

    inline QAtomicInt logCounter;
} // namespace Configs_sys

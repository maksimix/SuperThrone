#pragma once

#include <functional>

#include <include/database/entities/Profile.h>

namespace Subscription {
    enum class SingBoxSubType {
        fullConfig,
        outboundInJson,
        outboundJsonArray,
        outboundObject,
        invalid,
    };
    enum class XraySubType {
        outboundInJson,
        outboundJsonArray,
        outboundObject,
        invalid,
    };
    class RawUpdater {
    public:
        void update(const QString &str, bool needParse = true, bool isBase64Decoded = false);

        void updateSingBox(const QJsonDocument &doc, SingBoxSubType type);

        void updateXray(const QJsonDocument &doc, XraySubType type);

        void updateClash(const QString &str);

        void updateAmneziaVpnLink(const QString &str);

        void updateWireguardFileConfig(const QString &str);

        void updateSIP008(const QString &str);

        int gid_add_to = -1;

        QList<std::shared_ptr<Configs::Profile>> updated_order;
    };

    class GroupUpdater : public QObject {
        Q_OBJECT

    public:
        void AsyncUpdate(const QString &str, int _sub_gid = -1, const std::function<void()> &finish = nullptr);

        // _content_is_payload: `_str` already holds the profile data, so skip the HTTP fetch
        // that a gid would otherwise force. Everything downstream is unchanged, which is the
        // point - a local import gets the same diff, the same anti-wipe guards and the same
        // "keep what we have on a garbage payload" protection as a real subscription refresh.
        void Update(const QString &_str, int _sub_gid = -1, bool _not_sub_as_url = false,
                    bool _content_is_payload = false);

    signals:

        void asyncUpdateCallback(int gid);
    };

    extern GroupUpdater *groupUpdater;

    // Transfer format for moving an updated subscription between machines by hand: the group's
    // own settings plus every profile as a lossless json:// link. Measurements (latency, speeds)
    // are deliberately left out - they describe the exporting machine's network, not the
    // importing one's, and carrying them over would poison the ranking on arrival.
    constexpr int kGroupBundleVersion = 1;

    // Serializes a group to bundle JSON. Empty on failure (bad gid).
    QByteArray ExportGroupBundle(int gid, QString *error = nullptr);

    // Applies a bundle: resolves the target group by url, then by name, creating one when
    // neither matches, then mirrors the profile list. Returns the target gid, or -1 on a
    // malformed bundle. Runs synchronously; call it off the UI thread for large groups.
    int ImportGroupBundle(const QByteArray &bundle, QString *error = nullptr);
} // namespace Subscription

// Refreshes every subscription group serially. `finish` (if given) runs once the last
// group is done, on whichever thread finished it; it is also called immediately when a
// refresh is already in flight so callers never wait forever on a chained step.
void UI_update_all_groups(bool onlyAllowed = false, const std::function<void()> &finish = nullptr);

// True while UI_update_all_groups is walking the group list.
bool UI_update_all_groups_IsRunning();

#include "include/ui/group/dialog_manage_groups.h"

#include "include/configs/sub/GroupUpdater.hpp"
#include "include/global/GuiUtils.hpp"
#include "include/ui/group/GroupItem.h"
#include "include/ui/group/dialog_edit_group.h"

#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPointer>

#include "include/database/GroupsRepo.h"


#define AddGroupToListIfExist(_id)                       \
    auto __ent = Configs::dataManager->groupsRepo->GetGroup(_id); \
    if (__ent != nullptr) {                              \
        auto wI = new QListWidgetItem();                 \
        auto w = new GroupItem(this, __ent, wI);         \
        wI->setData(114514, _id);                        \
        ui->listWidget->addItem(wI);                     \
        ui->listWidget->setItemWidget(wI, w);            \
    }

DialogManageGroups::DialogManageGroups(QWidget *parent) : QDialog(parent), ui(new Ui::DialogManageGroups) {
    ui->setupUi(this);

    for (auto id: Configs::dataManager->groupsRepo->GetGroupsTabOrder()) {
        AddGroupToListIfExist(id)
    }

    connect(ui->listWidget, &QListWidget::itemDoubleClicked, this, [=,this](QListWidgetItem *wI) {
        auto w = dynamic_cast<GroupItem *>(ui->listWidget->itemWidget(wI));
        emit w->edit_clicked();
    });
}

DialogManageGroups::~DialogManageGroups() {
    delete ui;
}

void DialogManageGroups::on_add_clicked() {
    auto ent = Configs::dataManager->groupsRepo->NewGroup();
    auto dialog = new DialogEditGroup(ent, this);
    int ret = dialog->exec();
    dialog->deleteLater();

    if (ret == QDialog::Accepted) {
        Configs::dataManager->groupsRepo->AddGroup(ent);
        AddGroupToListIfExist(ent->id);
        MW_dialog_message(MwMessage::GroupsChanged, {});
    }
}

void DialogManageGroups::on_update_all_clicked() {
    if (QMessageBox::question(this, tr("Confirmation"), tr("Update all subscriptions?")) == QMessageBox::StandardButton::Yes) {
        UI_update_all_groups();
    }
}

void DialogManageGroups::on_import_bundle_clicked() {
    auto path = QFileDialog::getOpenFileName(this, tr("Import group from file"), {},
                                             tr("Throne group bundle (*.json);;All files (*)"));
    if (path.isEmpty()) return;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        MessageBoxWarning(software_name, tr("Could not read %1").arg(path));
        return;
    }
    // A bundle is text; anything this large is not one, and reading it would only stall the UI.
    if (file.size() > 50 * 1024 * 1024) {
        file.close();
        MessageBoxWarning(software_name, tr("File too large to be a group bundle."));
        return;
    }
    const auto bundle = file.readAll();
    file.close();

    const auto knownIds = Configs::dataManager->groupsRepo->GetAllGroupIds();

    // The parse-and-diff can chew through hundreds of profiles; off the UI thread, like every
    // other subscription update. The button stays disabled so a double click cannot start a
    // second import over the first one's half-applied state.
    ui->import_bundle->setEnabled(false);
    // QPointer: the user may close this dialog while the worker is still importing, and the
    // completion callback must not touch a destroyed widget. The import itself is unaffected -
    // it writes to the database, not to this dialog.
    QPointer<DialogManageGroups> self(this);
    runOnNewThread([self, bundle, knownIds] {
        QString error;
        const int gid = Subscription::ImportGroupBundle(bundle, &error);
        runOnUiThread([self, gid, error, knownIds] {
            if (gid < 0) {
                if (self) self->ui->import_bundle->setEnabled(true);
                MessageBoxWarning(software_name, error.isEmpty() ? QObject::tr("Import failed.") : error);
                return;
            }

            MW_dialog_message(MwMessage::GroupsChanged, {});

            auto imported = Configs::dataManager->groupsRepo->GetGroup(gid);
            MessageBoxInfo(software_name, QObject::tr("Imported into group \"%1\".")
                .arg(imported == nullptr ? QObject::tr("unknown") : imported->name));

            if (!self) return;
            self->ui->import_bundle->setEnabled(true);
            // Only a group the import created needs a row; an updated one already has its
            // widget, which rereads the entity on the GroupsChanged broadcast.
            if (!knownIds.contains(gid)) {
                self->addGroupRow(gid);
            }
        });
    });
}

void DialogManageGroups::addGroupRow(int gid) {
    AddGroupToListIfExist(gid)
}

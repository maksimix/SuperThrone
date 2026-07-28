#pragma once

#include <QWidget>
#include <QDialog>
#include <QMenu>
#include <QTableWidgetItem>

#include "ui_dialog_manage_groups.h"

QT_BEGIN_NAMESPACE
namespace Ui {
    class DialogManageGroups;
}
QT_END_NAMESPACE

class DialogManageGroups : public QDialog {
    Q_OBJECT

public:
    explicit DialogManageGroups(QWidget *parent = nullptr);

    ~DialogManageGroups() override;

private:
    Ui::DialogManageGroups *ui;

    // The AddGroupToListIfExist macro needs `ui` and lambda capture rules make it awkward
    // inside the import completion callback, hence a tiny member wrapper.
    void addGroupRow(int gid);

private slots:

    void on_add_clicked();

    void on_update_all_clicked();

    void on_import_bundle_clicked();
};

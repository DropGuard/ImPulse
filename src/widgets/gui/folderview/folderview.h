#pragma once

#include <QWidget>
#include <QStyledItemDelegate>
#include <QAbstractItemView>
#include <QFileSystemModel>
#include <QFileDialog>
#include <QElapsedTimer>
#include "gui/customwidgets/floatingwidgetcontainer.h"
#include "gui/idirectoryview.h"
#include "gui/folderview/foldergridview.h"
#include "gui/folderview/filesystemmodelcustom.h"
#include "gui/customwidgets/actionbutton.h"
#include "gui/customwidgets/styledcombobox.h"
#include "gui/folderview/fvoptionspopup.h"

namespace Ui {
class FolderView;
}

class FolderView : public FloatingWidgetContainer, public IDirectoryView {
    Q_OBJECT
    Q_INTERFACES(IDirectoryView)
  public:
    explicit FolderView(QWidget *parent = nullptr);
    ~FolderView() override;
    // the directory this view was last pointed at — what setDirectoryPath set,
    // regardless of what the tree widget has scrolled to
    const QString &directoryPath() const {
        return m_directoryPath;
    }

    int currentRow() const override;
    QList<int> selectedRows() const override;

  public slots:
    void show();
    void hide();
    void populate(int) override;
    void applyRows(const QList<DirectoryViewRow> &rows) override;
    void setThumbnail(int pos, std::shared_ptr<Thumbnail> thumb) override;
    void select(QList<int>) override;
    void select(int) override;
    void focusOn(int) override;
    void focusOnSelection() override;
    void setDirectoryPath(QString path) override;
    void setDragHover(int) override;
    void onFullscreenModeChanged(bool mode);
    void onSortingChanged(SortingMode mode);
    // the grid scope actions' landing strip: one-liners to the thumbnail
    // grid, which owns the actual movement (upstream #365)
    void gridSelectNext();
    void gridSelectPrev();
    void gridSelectAbove();
    void gridSelectBelow();
    void gridPageUp();
    void gridPageDown();
    void gridSelectFirst();
    void gridSelectLast();
    void gridSelectAll();
    void activateCurrent();

  protected:
    void wheelEvent(QWheelEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;

  protected slots:
    void onThumbnailSizeChanged(int newSize);
    void onZoomSliderValueChanged(int value);

  signals:
    void itemActivated(int);
    void thumbnailsRequested(QList<int>, int, bool, bool);
    void draggedOut();
    void sortingSelected(SortingMode);
    void directorySelected(QString path);
    void showFoldersChanged(bool mode);
    void copyUrlsRequested(QList<QString>, QString path);
    void moveUrlsRequested(QList<QString>, QString path);
    void droppedInto(const QMimeData *, QObject *, int);
    void draggedOver(int);

  private slots:
    void onSortingSelected(int);
    void readSettings();

    void onTreeViewClicked(QModelIndex index);
    void onDroppedInByIndex(QList<QString>, QModelIndex index);
    void toggleFilesystemView();
    void setPlacesPanel(bool mode);
    void onPlacesPanelButtonChecked(bool mode);
    void fsTreeScrollToCurrent();

    void onOptionsPopupButtonToggled(bool mode);
    void onOptionsPopupDismissed();
    void onViewModeSelected(FolderViewMode mode);

    void onSplitterMoved();
    void onHomeBtn();
    void onRootBtn();
    void onTreeViewTabOut();

  private:
    void attachDirectoryTree();
    void syncTree(const QString &path);

    Ui::FolderView *m_ui;
    FileSystemModelCustom *m_dirModel;
    bool m_treeAttached = false;
    FVOptionsPopup *m_optionsPopup;
    QElapsedTimer m_popupTimerClutch;
    QString m_directoryPath;
};

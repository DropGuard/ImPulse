## SOURCES FOR QIMGV GUI

target_sources(qimgv_widgets PRIVATE
    centralwidget.cpp
    contextmenu.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets_api/gui/ioverlayhost.cpp
    ${CMAKE_SOURCE_DIR}/src/widgets_api/gui/ioverlayhost.h
    # dialoghost.h lives in widgets_api, apart from its .cpp: AUTOMOC pairs a
    # header only with a same-directory .cpp, so it is listed here for moc
    ${CMAKE_SOURCE_DIR}/src/widgets_api/gui/dialoghost.h
    mainwindow.cpp

    customwidgets/actionbutton.cpp
    customwidgets/clickablelabel.cpp
    customwidgets/contextmenuitem.cpp
    customwidgets/floatingwidget.cpp
    customwidgets/floatingwidgetcontainer.cpp
    customwidgets/iconbutton.cpp
    customwidgets/iconwidget.cpp
    customwidgets/keysequenceedit.cpp
    customwidgets/menuitem.cpp
    customwidgets/overlaywidget.cpp
    customwidgets/pathselectormenuitem.cpp
    customwidgets/sidepanelwidget.cpp
    customwidgets/slidepanel.cpp
    customwidgets/spinboxinputfix.cpp
    customwidgets/thumbnailview.cpp
    customwidgets/thumbnailwidget.cpp
    customwidgets/thumbnailwindow.cpp
    customwidgets/thumbnailmodel.cpp
    customwidgets/thumbnaildelegate.cpp
    customwidgets/thumbnaillistview.cpp
    customwidgets/videoslider.cpp
    customwidgets/pushbuttonfocusind.cpp
    customwidgets/styledcombobox.cpp
    customwidgets/colorselectorbutton.cpp
    customwidgets/entryinfoitem.cpp
    customwidgets/settingsidebar.cpp

    dialogs/filereplacedialog.cpp
    dialogs/resizedialog.cpp
    dialogs/scripteditordialog.cpp
    dialogs/settingsdialog.cpp
    dialogs/settingsdialog_editors.cpp
    dialogs/shortcutcreatordialog.cpp
    dialogs/printdialog.cpp

    overlays/changelogwindow.cpp
    overlays/clickzoneoverlay.cpp
    overlays/controlsoverlay.cpp
    overlays/copyoverlay.cpp
    crop/cropoverlay.cpp
    overlays/floatingmessage.cpp
    overlays/floatingmessageproxy.cpp
    overlays/fullscreeninfooverlay.cpp
    overlays/fullscreeninfooverlayproxy.cpp
    overlays/imageinfooverlay.cpp
    overlays/imageinfooverlayproxy.cpp
    overlays/mapoverlay.cpp
    overlays/renameoverlay.cpp
    overlays/saveconfirmoverlay.cpp
    overlays/videocontrols.cpp
    overlays/videocontrolsproxy.cpp
    overlays/zoomindicatoroverlay.cpp
    overlays/zoomindicatoroverlayproxy.cpp

    crop/croppanel.cpp
    panels/mainpanel/mainpanel.cpp
    panels/mainpanel/thumbnailstrip.cpp
    panels/sidepanel/sidepanel.cpp

    panels/infobar/infobar.cpp
    panels/infobar/infobarproxy.cpp

    viewers/documentwidget.cpp
    viewers/imageviewerv2.cpp
    viewers/videoplayer.cpp
    viewers/videoplayerinitproxy.cpp
    viewers/viewerwidget.cpp

    folderview/foldergridview.cpp
    folderview/folderview.cpp
    folderview/filesystemmodelcustom.cpp
    folderview/treeviewcustom.cpp
    folderview/fvoptionspopup.cpp
)

# UI Files

target_sources(qimgv_widgets PRIVATE
    contextmenu.ui

    dialogs/filereplacedialog.ui
    dialogs/resizedialog.ui
    dialogs/scripteditordialog.ui
    dialogs/settingsdialog.ui
    dialogs/shortcutcreatordialog.ui
    dialogs/printdialog.ui

    overlays/changelogwindow.ui
    overlays/copyoverlay.ui
    overlays/floatingmessage.ui
    overlays/fullscreeninfooverlay.ui
    overlays/imageinfooverlay.ui
    overlays/renameoverlay.ui
    overlays/saveconfirmoverlay.ui
    overlays/videocontrols.ui

    crop/croppanel.ui
    panels/sidepanel/sidepanel.ui

    panels/infobar/infobar.ui

    folderview/folderview.ui
    folderview/fvoptionspopup.ui
)

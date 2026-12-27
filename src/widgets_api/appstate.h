#pragma once

// The application state Core owns and the views read: the State properties
// and the CurrentInfo projection.
// Its own header because its readers are not Core's clients: the window and
// the crop controller bind to State, and reaching it through core.h made
// every GUI file that renders state depend on the composition root — which
// itself includes the window, so the two headers depended on each other.
// Nothing here may include a component or a gui header.

#include <QProperty>
#include <QSize>
#include <QString>

#include "viewmodes.h" // ViewMode

// the projection Core maintains for the views: everything the title bar,
// info bars and overlays render is derived from this — views never store
// copies (upstream kept a mirror struct in MW that drifted from Core's
// state; the projection-in-state shape is what retires it)
struct CurrentInfo {
    int index = 0;
    int fileCount = 0;
    QString fileName;
    QString filePath;
    QString directoryName;
    QString directoryPath;
    QSize imageSize;
    qint64 fileSize = 0;
    bool slideshow = false;
    bool shuffle = false;
    bool edited = false;
};

struct State {
    // scalar state lives in QProperties: bindable storage for the pull-style
    // views (P2 of the unidirectional-flow refactor), plain operator= writes
    QProperty<bool> hasActiveImage{false};
    // the view mode is Core's decision, recorded here; the window subscribes
    // and runs the view dance on change. Every mode read in Core's decision
    // points is a state read — the window is a subscriber, not the source of
    // truth. The load-coupled surface cleanup (hiding the overlays for a
    // newly loaded folder) lives at the load site, not in this transition.
    QProperty<ViewMode> viewMode{MODE_DOCUMENT};
    // the GUI is waiting for the first ready frame: main defers showGui while
    // set, and onModelItemReady raises the window with the image already in it
    QProperty<bool> delayModel{false};
    QProperty<QString> currentFilePath{QString()};
    QProperty<QString> directoryPath{QString()};
    // the projection the views bind to — written by updateInfoString after
    // every mutation, read by the views on invalidation
    QProperty<CurrentInfo> currentInfo;
    QProperty<bool> slideshow{false};
    QProperty<bool> shuffle{false};
};

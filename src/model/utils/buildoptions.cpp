#include "buildoptions.h"

#include <QStringList>

QString buildOptionsText() {
    QStringList features;
#ifdef USE_MPV
    features << "USE_MPV";
#endif
#ifdef USE_EXIV2
    features << "USE_EXIV2";
#endif
#ifdef USE_KDE_BLUR
    features << "USE_KDE_BLUR";
#endif
#ifdef USE_OPENCV
    features << "USE_OPENCV";
#endif
    if(features.isEmpty())
        features << "--";
    return "Enabled build options:\n    " + features.join("\n    ") + "\n";
}

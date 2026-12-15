## SOURCES FOR QIMGV COMPONENTS

target_sources(qimgv_model PRIVATE
    animationsession.cpp
    animationruntime.cpp
    animationjob.cpp
    loadpolicycapture.cpp
    directorymodel.cpp
    documentexportqueue.cpp
    documentdrafts.cpp
    documenteditcoordinator.cpp
    directorypresenter.cpp
    editdraftstore.cpp
    editjob.cpp
    fullpixelscoordinator.cpp
    fileopsservice.cpp
    fileops/fileoperationrunner.cpp
    fileops/fileoperationpaths.cpp
    savejob.cpp

    scriptmanager/scriptmanager.cpp
    actionmanager/actionmanager.cpp
    actionmanager/shortcutprojection.cpp

    cache/cache.cpp
    cache/cacheitem.cpp
    cache/thumbnailcache.cpp

    loader/loader.cpp
    loader/loaderrunnable.cpp

    scaler/scaler.cpp
    scaler/scalerrunnable.cpp

    thumbnailer/thumbnailer.cpp
    thumbnailer/thumbnailerrunnable.cpp


    directorymanager/directorymanager.cpp
)

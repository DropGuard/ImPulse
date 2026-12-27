#pragma once

#include <QImage>
#include <QObject>
#include <functional>
#include <memory>
#include "components/workerpool/workerpool.h"
#include "sourcecontainers/imagestatic.h"
#include "sourcecontainers/loadpolicy.h"

// A keystroke transforms the current draft or its captured original. Only
// previews and uncached model requests need a full decode on the pool.
class EditJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    using Transform = std::function<std::unique_ptr<const QImage>(std::shared_ptr<const QImage>)>;

    EditJob(quint64 ticket, QString path, bool firstEdit, std::shared_ptr<ImageStatic> source, const LoadPolicy &policy,
            Transform transform);
    void run() override;

  signals:
    void finished(quint64 ticket, QString path, std::shared_ptr<ImageStatic> base,
                  std::shared_ptr<const QImage> pixels);

  private:
    std::shared_ptr<ImageStatic> fullImage() const;
    quint64 m_ticket;
    QString m_path;
    bool m_firstEdit;
    std::shared_ptr<ImageStatic> m_source;
    const LoadPolicy m_policy;
    Transform m_transform;
};

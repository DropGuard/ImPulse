#include <span>
#include <QThread>
#include "expectedcrash.h"
#include "gtest_qt.h"
#include <QImage>
#include "engineoperations.h"
#include <QTemporaryDir>
#include "components/fileopsservice.h"
#include "components/workerpool/workerpool.h"
#include <cstdio>
#include <new>
#include "utils/callbackboundary.h"
#include "components/workerpool/poolmutex.h"
#include <QApplication>
#include <stdexcept>
#include <thread>

import impulse.runtime;
import impulse.media;

TEST(ThreadContract, ApplicationAndObjectOwnerAreDistinctContracts) {
    ThreadContract::requireApplication("application owner");
    std::thread worker([] {
        QObject local;
        ThreadContract::requireOwner(&local, "worker-owned object");
    });
    worker.join();
}

TEST(ThreadContractDeathTest, WrongObjectThreadFailsInRelease) {
    EXPECT_DEATH(
        {
            suppressExpectedCoreDump();
            QObject owner;
            std::thread worker([&] {
                ThreadContract::requireOwner(&owner, "wrong owner");
            });
            worker.join();
        },
        "QObject owner thread required");
}

TEST(ThreadContractDeathTest, ModelServiceRejectsMutationFromWorker) {
    EXPECT_DEATH(
        {
            suppressExpectedCoreDump();
            WorkerPool pool(1);
            FileOpsService service(pool);
            std::thread worker([&] {
                service.cancel();
            });
            worker.join();
        },
        "QObject owner thread required");
}

TEST(CallbackBoundary, SuccessfulPayloadIsDeliveredOnce) {
    int delivered = 0;
    CallbackBoundary::invoke([&] {
        ++delivered;
    });
    EXPECT_EQ(delivered, 1);
    static_assert(noexcept(CallbackBoundary::invoke([] {
    })));
}

TEST(CallbackBoundaryDeathTest, AllocationFailureIsFatalAfterLocalCleanup) {
    EXPECT_DEATH(
        {
            suppressExpectedCoreDump();
            CallbackBoundary::invoke([] {
                struct Resource {
                    ~Resource() {
                        std::fputs("callback resource released\n", stderr);
                    }
                } resource;
                throw std::bad_alloc();
            });
        },
        "callback resource released");
}

TEST(PoolMutex, WaitReleasesAndReacquiresTheMutex) {
    PoolMutex mutex;
    std::condition_variable_any changed;
    bool ready = false;
    std::thread producer;
    {
        PoolLock lock(mutex);
        producer = std::thread([&] {
            PoolLock producerLock(mutex);
            ready = true;
            changed.notify_one();
        });
        while(!ready)
            lock.wait(changed);
        EXPECT_TRUE(ready);
    }
    producer.join();
}

TEST(EngineResample, RejectsShortBuffersAndInvalidDimensionsBeforeWriting) {
    const uchar input[4] = {1, 2, 3, 255};
    uchar output[4] = {};
    EXPECT_FALSE(EngineResample::resize(input, QSize(2, 1), output, QSize(1, 1)));
    EXPECT_FALSE(EngineResample::resize(input, QSize(1, 1), output, QSize(2, 1)));
    EXPECT_FALSE(EngineResample::resize(input, QSize(1, 1), output, QSize(-1, 2)));
    EXPECT_FALSE(EngineResample::sharpen(output, QSize(2, 1)));
    EXPECT_FALSE(EngineResample::sharpen(output, QSize(-1, 1)));
    EXPECT_EQ(output[3], 0);
}

// This exercises the real transfer, rather than duplicating affinity-helper
// death tests at every consumer. The worker owns both execution and deletion.
TEST(PoolOwnership, QObjectExecutionAndDestructionBelongToTheWorker) {
    struct Job final : QObject, PoolJob {
        Job(std::atomic_bool &ranFlag, std::atomic_bool &destroyedFlag) : ran(ranFlag), destroyed(destroyedFlag) {
        }
        ~Job() override {
            destroyed.store(thread() == QThread::currentThread());
        }
        void run() override {
            ran.store(thread() == QThread::currentThread());
        }
        std::atomic_bool &ran;
        std::atomic_bool &destroyed;
    };
    std::atomic_bool ran{false}, destroyed{false};
    WorkerPool pool(1);
    pool.submit(PoolOwner::Loader, 0, std::make_unique<Job>(ran, destroyed));
    pool.waitForOwner(PoolOwner::Loader);
    EXPECT_TRUE(ran.load());
    EXPECT_TRUE(destroyed.load());
}

TEST(EngineSeamDeathTest, RealRustCallbackContainsExceptionAndCleansLocals) {
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("text.png");
    QImage image(1, 1, QImage::Format_RGB32);
    image.fill(Qt::black);
    image.setText("contract", "payload");
    ASSERT_TRUE(image.save(path));
    const QByteArray encoded = path.toUtf8();
    EXPECT_DEATH(
        {
            suppressExpectedCoreDump();
            const auto status =
                EngineSeam::pngText(encoded.constData(), {+[](void *, EngineSeam::Bytes, EngineSeam::Bytes) noexcept {
                                                              CallbackBoundary::invoke([] {
                                                                  struct Resource {
                                                                      ~Resource() {
                                                                          std::fputs("seam local released\n", stderr);
                                                                      }
                                                                  } resource;
                                                                  throw std::runtime_error("injected sink conversion");
                                                              });
                                                          },
                                                          nullptr});
            (void)status;
        },
        "seam local released");
}

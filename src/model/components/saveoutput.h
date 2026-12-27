#pragma once
#include "savejob.h"

namespace DocumentInput {
// The receipt describes the observed encoded source, NOT every later draft's
// pixels and NOT an atomic filesystem commit. Input identifies the source row
// and revision observed by this save.
struct SaveOutput {
    InputVersion input;
    QString destination;
    SaveJob::Result result = SaveJob::Result::Failed;
    bool replacingSource = false;
    SaveJob::Receipt receipt;
};
} // namespace DocumentInput

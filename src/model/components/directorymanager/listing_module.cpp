module;
#include "listingfwd.h"
#include "folderendaction.h"
#include <QtContainerFwd>
#include <vector>

export module impulse.listing;

export {
    namespace Listing {
    QList<DirectoryViewRow> viewChanges(const QList<ListingViewEntry> &previousRows,
                                        const QList<ListingViewEntry> &next);
    QHash<QString, int> indexOf(const std::vector<FSEntry> &entries);
    ListingFileChanges changesBetween(const std::vector<FSEntry> &previous, const std::vector<FSEntry> &current);
    }

    // What a folder-boundary keypress means, given the configured FolderEndAction.
    // Pure: it takes the setting and the position navigation stepped to, and says
    // what should happen. NavigationController owns doing it (loading an image, switching folder,
    // showing a message), so the behavior can be tested for every configured value
    // instead of only the one this machine happens to have set.
    namespace FolderEnd {

    enum class Outcome {
        LoadIndex,           // an image in this folder, at `index`
        EnterAdjacentFolder, // leave for the next / previous sibling folder
        ReportBoundary       // nothing configured: there is nothing beyond this edge
    };

    struct Decision {
        Outcome outcome = Outcome::ReportBoundary;
        int index = -1; // only meaningful for LoadIndex
    };

    // `index` is already stepped (+1 or -1) and may be out of range; `count` is the
    // number of files in the folder. Which edge was hit is the caller's business —
    // nextImage() and prevImage() already know, and it only picks the message.
    Decision decide(FolderEndAction action, int index, unsigned long count);

    } // namespace FolderEnd
}

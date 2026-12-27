#pragma once

enum class CellStyle {
    Simple,        // the thumbnail alone, centered
    Normal,        // labelled; the thumbnail stands on its label (the folder grid)
    NormalCentered // labelled; wide thumbnails centered (the strip)
};

struct CellConfig {
    int thumbnailSize = 120;
    int padding = 5;
    int marginX = 2;
    int marginY = 2;
    CellStyle style = CellStyle::Simple;
};

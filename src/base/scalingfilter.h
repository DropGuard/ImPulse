#pragma once

// Persisted as integer values by Settings; keep the order stable.
enum ScalingFilter {
    QI_FILTER_NEAREST,
    QI_FILTER_BILINEAR,
    QI_FILTER_BILINEAR_SHARPEN,
    QI_FILTER_HIGH_QUALITY,
    QI_FILTER_HIGH_QUALITY_SHARPEN
};

constexpr bool usesHighQualityResampling(ScalingFilter filter) {
    return filter == QI_FILTER_HIGH_QUALITY || filter == QI_FILTER_HIGH_QUALITY_SHARPEN;
}

module;
#include <QKeySequence>
#include <QMap>
#include <QStringList>
#include <utility>

module impulse.input;

bool isPointerToken(const QString &sequence) {
    auto token = QStringView(sequence).mid(sequence.lastIndexOf(QLatin1Char('+')) + 1);
    if(token == QLatin1String("WheelUp") || token == QLatin1String("WheelDown"))
        return true;
    constexpr auto doubleClick = QLatin1String("_DoubleClick");
    if(token.endsWith(doubleClick))
        token.chop(doubleClick.size());
    return token == QLatin1String("LMB") || token == QLatin1String("RMB") || token == QLatin1String("MiddleButton") ||
           token == QLatin1String("XButton1") || token == QLatin1String("XButton2");
}

// Canonicalize before storing or comparing. Qt accepts alternate modifier
// orders and key names, and Return and keypad Enter share one binding.
QString canonicalToken(const QString &token) {
    if(isPointerToken(token)) {
        auto parts = token.split(QLatin1Char('+'));
        const auto button = parts.takeLast();
        for(const auto &part : std::as_const(parts)) {
            if(!modifierNames().contains(part))
                return {};
        }
        parts.removeDuplicates();
        parts.sort(); // same order as event capture
        parts.append(button);
        return parts.join(QLatin1Char('+'));
    }
    const auto seq = QKeySequence::fromString(token);
    if(seq.isEmpty() || seq[0].key() == Qt::Key_unknown)
        return {};
    if(seq.count() == 1)
        return QKeySequence(normalizedKey(seq[0])).toString(QKeySequence::PortableText);
    return seq.toString(QKeySequence::PortableText);
}

QList<QKeySequence> sequencesForToken(const QString &token) {
    const auto seq = QKeySequence::fromString(token);
    if(seq.isEmpty())
        return {};
    if(seq.count() == 1) {
        const auto key = normalizedKey(seq[0]);
        if(key.key() == Qt::Key_Enter)
            return {QKeySequence(key.keyboardModifiers() | Qt::Key_Return), QKeySequence(key)};
        if(key.key() == Qt::Key_Escape)
            return {QKeySequence(key)};
    }
    return {seq};
}

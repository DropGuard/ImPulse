module;
#include <QMap>
#include <QString>

module impulse.input;

namespace {
QMap<quint32, QString> makeNativeKeyNames() {
    // key codes as reported by QKeyEvent::nativeScanCode()
    QMap<quint32, QString> keys;
#ifdef _WIN32
    // windows keymap for qimgv

    // row 1
    keys.insert(1, "Esc");
    keys.insert(59, "F1");
    keys.insert(60, "F2");
    keys.insert(61, "F3");
    keys.insert(62, "F4");
    keys.insert(63, "F5");
    keys.insert(64, "F6");
    keys.insert(65, "F7");
    keys.insert(66, "F8");
    keys.insert(67, "F9");
    keys.insert(68, "F10");
    keys.insert(87, "F11");
    keys.insert(88, "F12");
    //keys.insert(  , "Print" );
    keys.insert(70, "ScrollLock");
    keys.insert(69, "Pause");

    // row 2
    keys.insert(41, "`");
    keys.insert(2, "1");
    keys.insert(3, "2");
    keys.insert(4, "3");
    keys.insert(5, "4");
    keys.insert(6, "5");
    keys.insert(7, "6");
    keys.insert(8, "7");
    keys.insert(9, "8");
    keys.insert(10, "9");
    keys.insert(11, "0");
    keys.insert(12, "-");
    keys.insert(13, "=");
    keys.insert(14, "Backspace");
    keys.insert(338, "Ins");
    keys.insert(327, "Home");
    keys.insert(329, "PgUp");

    // row 3
    keys.insert(15, "Tab");
    keys.insert(16, "Q");
    keys.insert(17, "W");
    keys.insert(18, "E");
    keys.insert(19, "R");
    keys.insert(20, "T");
    keys.insert(21, "Y");
    keys.insert(22, "U");
    keys.insert(23, "I");
    keys.insert(24, "O");
    keys.insert(25, "P");
    keys.insert(26, "[");
    keys.insert(27, "]");
    keys.insert(28, "Enter"); // Qt outputs "Return" here and "Enter" on numpad
    keys.insert(339, "Del");
    keys.insert(335, "End");
    keys.insert(337, "PgDown");

    // row 4
    keys.insert(58, "CapsLock");
    keys.insert(30, "A");
    keys.insert(31, "S");
    keys.insert(32, "D");
    keys.insert(33, "F");
    keys.insert(34, "G");
    keys.insert(35, "H");
    keys.insert(36, "J");
    keys.insert(37, "K");
    keys.insert(38, "L");
    keys.insert(39, ";");
    keys.insert(40, "'");
    keys.insert(43, "\\");

    // row 5
    keys.insert(44, "Z");
    keys.insert(45, "X");
    keys.insert(46, "C");
    keys.insert(47, "V");
    keys.insert(48, "B");
    keys.insert(49, "N");
    keys.insert(50, "M");
    keys.insert(51, ",");
    keys.insert(52, ".");
    keys.insert(53, "/");
    keys.insert(328, "Up");

    // row 6
    keys.insert(57, "Space");
    keys.insert(349, "Menu");
    keys.insert(331, "Left");
    keys.insert(336, "Down");
    keys.insert(333, "Right");

    // numpad
    keys.insert(325, "NumLock");
    keys.insert(309, "/");
    keys.insert(55, "*");
    keys.insert(74, "-");
    keys.insert(71, "7");
    keys.insert(72, "8");
    keys.insert(73, "9");
    keys.insert(78, "+");
    keys.insert(75, "4");
    keys.insert(76, "5");
    keys.insert(77, "6");
    keys.insert(79, "1");
    keys.insert(80, "2");
    keys.insert(81, "3");
    keys.insert(284, "Enter");
    keys.insert(82, "0");
    keys.insert(83, ".");

    // special
    //keys.insert( ?? , "Wake Up" ); // "Fn" key on thinkpad
    keys.insert(86, "<"); // near left shift (iso layout)
    //keys.insert(??, "PgBack");
    //keys.insert(??, "PgForward");

    // looks like qt 6.7.0 changed nativeScanCode() values on windows
    // see https://github.com/easymodo/qimgv/issues/539
    keys.insert(57426, "Ins");
    keys.insert(57415, "Home");
    keys.insert(57417, "PgUp");
    keys.insert(57427, "Del");
    keys.insert(57423, "End");
    keys.insert(57425, "PgDown");
    keys.insert(57416, "Up");
    keys.insert(57437, "Menu");
    keys.insert(57419, "Left");
    keys.insert(57424, "Down");
    keys.insert(57421, "Right");
    // numpad
    keys.insert(57413, "NumLock");
    keys.insert(57397, "/");
    keys.insert(57372, "Enter");

#elif defined(__linux__) || defined(__FreeBSD__)
    // linux keymap for qimgv

    // row 1
    keys.insert(9, "Esc");
    keys.insert(67, "F1");
    keys.insert(68, "F2");
    keys.insert(69, "F3");
    keys.insert(70, "F4");
    keys.insert(71, "F5");
    keys.insert(72, "F6");
    keys.insert(73, "F7");
    keys.insert(74, "F8");
    keys.insert(75, "F9");
    keys.insert(76, "F10");
    keys.insert(95, "F11");
    keys.insert(96, "F12");
    keys.insert(107, "Print");
    keys.insert(78, "ScrollLock");
    keys.insert(127, "Pause");

    // row 2
    keys.insert(49, "`");
    keys.insert(10, "1");
    keys.insert(11, "2");
    keys.insert(12, "3");
    keys.insert(13, "4");
    keys.insert(14, "5");
    keys.insert(15, "6");
    keys.insert(16, "7");
    keys.insert(17, "8");
    keys.insert(18, "9");
    keys.insert(19, "0");
    keys.insert(20, "-");
    keys.insert(21, "=");
    keys.insert(22, "Backspace");
    keys.insert(118, "Ins");
    keys.insert(110, "Home");
    keys.insert(112, "PgUp");

    // row 3
    keys.insert(23, "Tab");
    keys.insert(24, "Q");
    keys.insert(25, "W");
    keys.insert(26, "E");
    keys.insert(27, "R");
    keys.insert(28, "T");
    keys.insert(29, "Y");
    keys.insert(30, "U");
    keys.insert(31, "I");
    keys.insert(32, "O");
    keys.insert(33, "P");
    keys.insert(34, "[");
    keys.insert(35, "]");
    keys.insert(36, "Enter"); // Qt outputs "Return" here and "Enter" on numpad
    keys.insert(119, "Del");
    keys.insert(115, "End");
    keys.insert(117, "PgDown");

    // row 4
    keys.insert(66, "CapsLock");
    keys.insert(38, "A");
    keys.insert(39, "S");
    keys.insert(40, "D");
    keys.insert(41, "F");
    keys.insert(42, "G");
    keys.insert(43, "H");
    keys.insert(44, "J");
    keys.insert(45, "K");
    keys.insert(46, "L");
    keys.insert(47, ";");
    keys.insert(48, "'");
    keys.insert(51, "\\");

    // row 5
    keys.insert(52, "Z");
    keys.insert(53, "X");
    keys.insert(54, "C");
    keys.insert(55, "V");
    keys.insert(56, "B");
    keys.insert(57, "N");
    keys.insert(58, "M");
    keys.insert(59, ",");
    keys.insert(60, ".");
    keys.insert(61, "/");
    keys.insert(111, "Up");

    // row 6
    keys.insert(65, "Space");
    keys.insert(135, "Menu");
    keys.insert(113, "Left");
    keys.insert(116, "Down");
    keys.insert(114, "Right");

    // numpad
    keys.insert(77, "NumLock");
    keys.insert(106, "/");
    keys.insert(63, "*");
    keys.insert(82, "-");
    keys.insert(79, "7");
    keys.insert(80, "8");
    keys.insert(81, "9");
    keys.insert(86, "+");
    keys.insert(83, "4");
    keys.insert(84, "5");
    keys.insert(85, "6");
    keys.insert(87, "1");
    keys.insert(88, "2");
    keys.insert(89, "3");
    keys.insert(104, "Enter");
    keys.insert(90, "0");
    keys.insert(91, ".");

    // special
    keys.insert(151, "WakeUp"); // "Fn" key on thinkpad
    keys.insert(94, "<");       // near left shift (iso layout)
    keys.insert(166, "Back");
    keys.insert(167, "Forward");
#endif
    return keys;
}
} // namespace

const QMap<quint32, QString> &nativeKeyNames() {
    static const auto names = makeNativeKeyNames();
    return names;
}

const QMap<QString, Qt::KeyboardModifier> &modifierNames() {
    static const QMap<QString, Qt::KeyboardModifier> names{
        {QStringLiteral("Ctrl"), Qt::ControlModifier},
        {QStringLiteral("Alt"), Qt::AltModifier},
        {QStringLiteral("Meta"), Qt::MetaModifier},
        {QStringLiteral("Shift"), Qt::ShiftModifier},
    };
    return names;
}

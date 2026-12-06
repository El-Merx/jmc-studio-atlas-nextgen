#pragma once

namespace atlas::ui {

/// JMC Studio ATLAS — CANVAS Dark Studio Stylesheet (Qt 6 QSS)
inline constexpr const char* kCanvasDarkQss = R"QSS(
QMainWindow, QWidget {
    background-color: #0E1015;
    color: #E6EAF2;
    font-family: "Segoe UI", "Inter", sans-serif;
    font-size: 12px;
}
QFrame#TopTransportBar {
    background-color: #141821;
    border-bottom: 1px solid #252B37;
}
QListWidget#NavRail {
    background-color: #12151D;
    border-right: 1px solid #252B37;
    outline: none;
    padding: 6px;
}
QListWidget#NavRail::item {
    padding: 10px 12px;
    border-radius: 6px;
    margin-bottom: 4px;
    color: #A0AABF;
}
QListWidget#NavRail::item:selected {
    background-color: #1E2636;
    color: #00D4FF;
    font-weight: 600;
    border-left: 3px solid #00D4FF;
}
QListWidget#NavRail::item:hover {
    background-color: #191F2C;
}
QGroupBox {
    background-color: #151922;
    border: 1px solid #252B37;
    border-radius: 8px;
    margin-top: 12px;
    padding: 12px;
    font-weight: 600;
    color: #C7D0E0;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 12px;
    padding: 0 6px;
}
QPushButton {
    background-color: #1F2633;
    border: 1px solid #2F384A;
    border-radius: 5px;
    padding: 6px 12px;
    color: #E6EAF2;
    font-weight: 500;
}
QPushButton:hover {
    background-color: #283142;
    border-color: #00D4FF;
}
QPushButton:checked {
    background-color: #005B73;
    border-color: #00D4FF;
    color: #FFFFFF;
}
QPushButton#RecordBtn:checked {
    background-color: #A81C2E;
    border-color: #FF4B5C;
}
QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit {
    background-color: #0C0E13;
    border: 1px solid #2C3444;
    border-radius: 4px;
    padding: 4px 8px;
    color: #E6EAF2;
}
QTableWidget {
    background-color: #0C0E13;
    gridline-color: #202632;
    border: 1px solid #252B37;
}
QHeaderView::section {
    background-color: #171C26;
    color: #A0AABF;
    padding: 5px;
    border: none;
    border-bottom: 1px solid #252B37;
}
QProgressBar {
    background-color: #0A0C10;
    border: 1px solid #252B37;
    border-radius: 3px;
    text-align: center;
}
QProgressBar::chunk {
    background-color: #00E676;
}
QSlider::groove:horizontal {
    height: 4px;
    background: #252B37;
    border-radius: 2px;
}
QSlider::handle:horizontal {
    background: #00D4FF;
    width: 12px;
    height: 12px;
    margin: -4px 0;
    border-radius: 6px;
}
)QSS";

} // namespace atlas::ui

"""Colours of the GUI.

The two ways to run the system have the same colours as in the figures of bench/plot.py. The colours
of the classes were chosen so that they can also be told apart with a colour vision deficiency. A
colour never stands alone: the name is always next to it.
"""

ON = "#257de0"  # Headroom at work
OFF = "#f47230"  # Linux as it is

CLASSES = {
    "INTERACTIVE": "#008a17",
    "BATCH": "#f2a600",
    "IO_BOUND": "#6a4ce2",
    "IDLE": "#c2c2c2",
}

INK, SOFT = "#191919", "#666666"  # text
GRID, AXIS = "#e7e7e7", "#c2c2c2"
SURFACE, PLANE = "#ffffff", "#f5f5f5"  # tables and graphs, and what is around them

SHEET = f"""
QWidget {{ color: {INK}; background: {PLANE}; }}
QTableView, QLineEdit, QScrollArea {{ background: {SURFACE}; border: 1px solid {AXIS}; }}
QTableView {{ gridline-color: {GRID}; selection-background-color: #dcebfc; selection-color: {INK}; }}
QHeaderView::section {{ background: {PLANE}; color: {SOFT}; border: none;
                        border-bottom: 1px solid {AXIS}; padding: 3px; }}
QLabel[soft="true"] {{ color: {SOFT}; }}
QLabel[big="true"] {{ font-size: 17px; font-weight: bold; }}
QPushButton {{ background: {SURFACE}; border: 1px solid {AXIS}; border-radius: 4px;
               padding: 5px 12px; }}
QPushButton:hover {{ border-color: {SOFT}; }}
QPushButton:disabled {{ color: {AXIS}; }}
QPushButton#optimizer {{ font-size: 15px; font-weight: bold; padding: 9px 20px; color: {INK};
                         border: 2px solid {OFF}; }}
QPushButton#optimizer:checked {{ background: {ON}; color: white; border-color: {ON}; }}
QProgressBar {{ background: {GRID}; border: none; border-radius: 3px; text-align: center;
                height: 16px; }}
QProgressBar::chunk {{ background: #9dc8f7; border-radius: 3px; }}
"""

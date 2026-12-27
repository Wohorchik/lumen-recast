// bind_ lines for the launcher's Controls page (input_bindings.hpp).
#include "input_bindings.hpp"
#include "lang.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>

#include "ini.h"

// input_map.c reads the bind_ lines through cfg_get and logs through rt_log: the launcher answers from the file being
// loaded and keeps no log. cfg_double is only read for the stick dead zones, which the launcher does not use.
static const IniFile *g_ini;
static std::string g_vals[ACTION_COUNT];
extern "C" const char *cfg_get(const char *name) {
    static const char pfx[] = "TOTK_BIND_";
    if (!g_ini || strncmp(name, pfx, sizeof pfx - 1)) return nullptr;
    for (int a = 0; a < ACTION_COUNT; a++)
        if (!strcmp(name + sizeof pfx - 1, input_action_name(a)))
            return g_ini->get(bind_ini_key(a), &g_vals[a]) ? g_vals[a].c_str() : nullptr;
    return nullptr;
}
extern "C" double cfg_double(const char *) { return 0; }
extern "C" void rt_log(const char *, ...) {}

std::string bind_ini_key(int action) {
    std::string k = "bind_";
    for (const char *p = input_action_name(action); p && *p; p++) k += (char)tolower((unsigned char)*p);
    return k;
}

void bind_load(BindModel *m, const IniFile &ini) {
    g_ini = &ini;
    input_map_configure();
    g_ini = nullptr;
    m->map = input_map;
    for (int a = 0; a < ACTION_COUNT; a++) m->orig[a] = bind_line(*m, a);
}

std::string bind_line(const BindModel &m, int action) {
    char line[256];
    input_map_line(&m.map, action, line, sizeof line);
    return line;
}

bool bind_changed(const BindModel &m) {
    for (int a = 0; a < ACTION_COUNT; a++)
        if (bind_line(m, a) != m.orig[a]) return true;
    return false;
}

int bind_store(const BindModel &m, IniFile &ini) {
    int n = 0;
    for (int a = 0; a < ACTION_COUNT; a++) {
        std::string line = bind_line(m, a);
        if (line == m.orig[a]) continue;
        if (line.empty()) ini.unset(bind_ini_key(a));
        else ini.set(bind_ini_key(a), line, "input");
        n++;
    }
    return n;
}

void bind_reset(BindModel *m) {
    input_map_reset();
    m->map = input_map;
}

const char *bind_action_label(int action) {
    static const Text names[ACTION_COUNT] = {
        "A", "B", "X", "Y", {"Нажатие левого стика", "Left stick press"}, {"Нажатие правого стика", "Right stick press"}, "L", "R", "ZL", "ZR", {"+ (меню)",
                "+ (menu)"}, {"− (карта)",
                "− (map)"},
        {"Крестовина влево", "D-pad left"}, {"Крестовина вверх", "D-pad up"}, {"Крестовина вправо", "D-pad right"}, {"Крестовина вниз", "D-pad down"},
        {"Движение влево", "Move left"}, {"Движение вперёд", "Move forward"}, {"Движение вправо", "Move right"}, {"Движение назад", "Move back"},
        {"Камера влево", "Camera left"}, {"Камера вверх", "Camera up"}, {"Камера вправо", "Camera right"}, {"Камера вниз", "Camera down"}, {"Встряхнуть", "Shake"}};
    return action >= 0 && action < ACTION_COUNT ? names[action] : "?";
}

std::string bind_key_label(int key) {
    switch (key) {
    case KEY_NONE: return "—";
    case KEY_MOUSE_L: return tr("Левая кнопка мыши", "Left mouse button");
    case KEY_MOUSE_R: return tr("Правая кнопка мыши", "Right mouse button");
    case KEY_MOUSE_M: return tr("Средняя кнопка мыши", "Middle mouse button");
    case KEY_MOUSE_X1: return tr("Мышь X1", "Mouse X1");
    case KEY_MOUSE_X2: return tr("Мышь X2", "Mouse X2");
    case KEY_SPACE: return tr("Пробел", "Space");
    case KEY_LSHIFT: return tr("Левый Shift", "Left Shift");
    case KEY_RSHIFT: return tr("Правый Shift", "Right Shift");
    case KEY_LCTRL: return tr("Левый Ctrl", "Left Ctrl");
    case KEY_RCTRL: return tr("Правый Ctrl", "Right Ctrl");
    case KEY_LALT: return tr("Левый Alt", "Left Alt");
    case KEY_UP: return tr("Стрелка вверх", "Up arrow");
    case KEY_DOWN: return tr("Стрелка вниз", "Down arrow");
    case KEY_LEFT: return tr("Стрелка влево", "Left arrow");
    case KEY_RIGHT: return tr("Стрелка вправо", "Right arrow");
    default: break;
    }
    const char *n = input_key_name(key);
    if (!n) return "?";
    std::string s = n;
    for (char &c : s) c = (char)toupper((unsigned char)c);
    return s;
}

const char *bind_pad_label(int pad) {
    static const Text names[PAD_COUNT] = {
        "—", {"Нижняя (A / Крест)", "Bottom (A / Cross)"}, {"Правая (B / Круг)", "Right (B / Circle)"}, {"Левая (X / Квадрат)", "Left (X / Square)"}, {"Верхняя (Y / Треугольник)",
                "Top (Y / Triangle)"},
        {"Нажатие левого стика", "Left stick press"}, {"Нажатие правого стика", "Right stick press"}, {"Левый бампер (LB / L1)", "Left bumper (LB / L1)"}, {"Правый бампер (RB / R1)",
                "Right bumper (RB / R1)"},
        "Start / Menu / Options", "Back / View / Create", {"Крестовина влево", "D-pad left"}, {"Крестовина вверх", "D-pad up"},
        {"Крестовина вправо", "D-pad right"}, {"Крестовина вниз", "D-pad down"}, {"Левый курок (LT / L2)", "Left trigger (LT / L2)"}, {"Правый курок (RT / R2)",
                "Right trigger (RT / R2)"},
        {"Задняя левая 1", "Back left 1"}, {"Задняя правая 1", "Back right 1"}, {"Задняя левая 2", "Back left 2"}, {"Задняя правая 2", "Back right 2"}};
    return pad >= 0 && pad < PAD_COUNT ? names[pad] : "?";
}

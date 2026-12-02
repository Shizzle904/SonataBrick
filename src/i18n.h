#ifndef VIBE_I18N_H
#define VIBE_I18N_H

typedef enum {
    LANG_ZH = 0,
    LANG_EN = 1,
    LANG_COUNT = 2
} UiLang;

extern UiLang g_ui_lang;

static inline const char *TR(const char *zh, const char *en) {
    return (__atomic_load_n(&g_ui_lang, __ATOMIC_RELAXED) == LANG_ZH) ? zh : en;
}

#endif /* VIBE_I18N_H */

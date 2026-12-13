/* SPDX-License-Identifier: GPL-3.0-only */
/* The installed Settings trees have a root, a choice or another descriptor
 * below it, and a long-press menu on Column Order. No controller or RVX frame
 * is created. Keep only descriptor indices, never callback-supplied text. */
static struct {
    rv_extension_handle host;
    struct context ctx;
    const struct screen *root, *page;
    const struct rvx_setting *choice;
    int32_t parent_row;
    int32_t *selection;
    uint8_t rows[32]; /* visible -> declared, including all bits of a multi */
} settings;

/* rv_ui_select from a dynamic list's select or long-press action, e.g. to
 * follow a moved column. Outside those calls selection belongs to Classic. */
int rvx_panel_select(Pkg *pkg, const char *id, u32 row)
{
    if (!settings.selection || settings.ctx.self != pkg ||
        !cfw_string_equal(id, settings.page->id))
        return 0;
    *settings.selection = row;
    return 1;
}

static const struct screen *settings_target(Pkg *pkg, const struct row *row)
{
    if (row->kind != RV_ROW_KIND_PUSH)
        return NULL;
    /* Settings descriptors live in the permanent main module or the core. */
    const struct rvx_descriptor *d = pkg ? pkg->modules[0].desc : NULL;
    const struct screen *screens = d ? d->screens : rvx_core_screens;
    u32 count = d ? d->screen_count : rvx_core_screen_count;
    for (u32 i = 0; i < count; i++) {
        const struct screen *s = screens + i;
        if (cfw_string_equal(s->id, row->screen) &&
            (s->kind == RV_SCREEN_KIND_LIST || s->kind == RV_SCREEN_KIND_TEXT ||
             s->kind == RV_SCREEN_KIND_DYNAMIC_LIST))
            return s;
    }
    return NULL;
}

/* Ask availability once per change. Drawing and selection must use the same
 * mapping even when changing Format, Columns or Debugging hides other rows. */
static int settings_refresh(struct rv_panel *p)
{
    const struct screen *s = settings.page;
    const struct rvx_setting *c = settings.choice;
    struct context *ctx = &settings.ctx;
    p->flags = 0;
    if (ctx->row >= 0 || c || s->kind == RV_SCREEN_KIND_LIST) {
        u32 n = ctx->row >= 0 ? s->context_count : c ? c->label_count : s->list.count;
        if (n > sizeof settings.rows)
            return RV_PANEL_UNAVAILABLE;
        p->count = 0;
        for (u32 i = 0; i < n; i++) {
            if (ctx->row >= 0) {
                const struct context_row *r = s->context_rows + i;
                if (r->available && !r->available(ctx))
                    continue;
            } else if (c) {
                if (!rvx_value_shown(ctx->self, c, i))
                    continue;
            } else if (s->list.available && !s->list.available(ctx, i)) {
                continue;
            }
            settings.rows[p->count++] = i;
        }
        if (ctx->row >= 0)
            p->count++; /* Cancel */
        if (c && c->screen == RV_SCREEN_KIND_CHOICE) {
            int value = rvx_shown_value(ctx->self, c->key);
            for (int i = 0; i < p->count; i++)
                if (settings.rows[i] == value)
                    p->selected = i;
        }
    } else if (s->kind == RV_SCREEN_KIND_TEXT) {
        p->flags = RV_PANEL_TEXT;
        p->count = s->text.count;
    } else {
        p->count = s->dynamic.count(ctx);
    }
    if ((u32)p->selected >= (u32)p->count)
        p->selected = p->count ? p->count - 1 : 0;
    return RV_PANEL_OK;
}

static void settings_row(struct rv_panel *p, int index)
{
    const struct screen *s = settings.page;
    const struct rvx_setting *c = settings.choice;
    struct context *ctx = &settings.ctx;
    Pkg *pkg = ctx->self;
    if (ctx->row >= 0) {
        p->label = index + 1 == p->count ? rvx_text(NULL, CORE_TEXT(cancel))
            : rvx_text(pkg, s->context_rows[settings.rows[index]].row.label);
    } else if (c) {
        u32 i = settings.rows[index];
        p->label = rvx_value_text(pkg, c, i, 0);
        if (c->screen == RV_SCREEN_KIND_MULTI_CHOICE) {
            u32 bits = rvx_get_int(pkg, c->key);
            p->value = rvx_text(NULL, bits & (1u << i) ? CORE_TEXT(on) : CORE_TEXT(off));
        } else if (i == (u32)rvx_shown_value(pkg, c->key)) {
            p->value = rvx_text(NULL, CORE_TEXT(usb_mode, current));
        }
    } else if (s->kind == RV_SCREEN_KIND_TEXT) {
        const char *line = s->text.line_text ? s->text.line_text(ctx, index) : NULL;
        p->label = line ? line : rvx_text(pkg, s->text.lines[index]);
    } else if (s->kind == RV_SCREEN_KIND_DYNAMIC_LIST) {
        p->label = s->dynamic.row(ctx, index, &p->value);
    } else {
        u32 i = settings.rows[index];
        const struct row *r = s->list.rows + i;
        const char *text = r->text ? r->text(ctx) : NULL;
        p->label = text ? text : rvx_text(pkg, r->label);
        if (r->kind == RV_ROW_KIND_SETTING)
            p->value = rvx_setting_label(pkg, r->key);
        if (!p->value && s->list.panes)
            p->value = rvx_pane_caption(s->list.panes + i, pkg, ctx);
    }
}

static void settings_close_page(void)
{
    settings.ctx.row = -1;
    if (settings.page->closed)
        settings.page->closed(&settings.ctx);
}

static int settings_back(struct rv_panel *p)
{
    if (settings.ctx.row >= 0) {
        p->selected = settings.ctx.row;
        settings.ctx.row = -1;
    } else {
        if (!settings.choice) {
            settings_close_page();
            if (settings.page == settings.root) {
                settings.host = NULL;
                return RV_PANEL_CLOSE;
            }
        }
        settings.choice = NULL;
        settings.page = settings.root;
        p->selected = settings.parent_row;
    }
    return settings_refresh(p);
}

static int settings_select(struct rv_panel *p, int index)
{
    const struct screen *s = settings.page;
    const struct rvx_setting *c = settings.choice;
    struct context *ctx = &settings.ctx;
    Pkg *pkg = ctx->self;
    p->selected = index;
    if (ctx->row >= 0) {
        if (index + 1 == p->count)
            return settings_back(p);
        const struct row *r = &s->context_rows[settings.rows[index]].row;
        p->selected = ctx->row;
        settings.selection = &p->selected;
        r->action(ctx);
        settings.selection = NULL;
        ctx->row = -1;
    } else if (c) {
        u32 i = settings.rows[index];
        if (c->screen == RV_SCREEN_KIND_CHOICE) {
            rvx_set_int(pkg, c->key, i);
            return settings_back(p);
        }
        rvx_set_int(pkg, c->key, (u32)rvx_get_int(pkg, c->key) ^ (1u << i));
    } else if (s->kind == RV_SCREEN_KIND_DYNAMIC_LIST && pkg) {
        settings.selection = &p->selected;
        int pop = s->dynamic.select && s->dynamic.select(ctx, index);
        settings.selection = NULL;
        if (pop)
            return settings_back(p);
    } else if (s->kind != RV_SCREEN_KIND_TEXT) {
        if (!pkg) {
            /* USB Mode: share the write, but present Help here. */
            const struct screen *help = rvx_usb_mode_choose(index);
            if (!help)
                return settings_back(p);
            settings.page = help;
        } else {
            const struct row *r = s->list.rows + settings.rows[index];
            if (r->kind == RV_ROW_KIND_SETTING) {
                c = rvx_declaration(pkg, r->key);
                if (c && c->type == RV_SETTING_TYPE_BOOL) {
                    rvx_set_int(pkg, r->key, !rvx_get_int(pkg, r->key));
                    return settings_refresh(p);
                }
                if (!c || (c->screen != RV_SCREEN_KIND_CHOICE &&
                           c->screen != RV_SCREEN_KIND_MULTI_CHOICE))
                    return RV_PANEL_UNAVAILABLE;
                settings.choice = c;
            } else {
                const struct screen *child = settings_target(pkg, r);
                if (!child)
                    return RV_PANEL_UNAVAILABLE;
                settings.page = child;
            }
        }
        settings.parent_row = index;
        p->selected = 0;
    }
    return settings_refresh(p);
}

int rv_ui_settings_panel(rv_extension_handle self, struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) {
        const struct frame *f = rvx_shown();
        const struct installed *i = settings_entry(arg);
        if (!f || f->ctx.self != (Pkg *)self || !i)
            return RV_PANEL_UNAVAILABLE;
        const struct screen *s = settings_target(i->pkg, &i->entry->row);
        if (!s)
            return RV_PANEL_UNAVAILABLE;
        if (settings.host)
            settings_close_page();
        settings.host = self;
        settings.ctx.self = i->pkg;
        settings.ctx.row = -1;
        settings.root = settings.page = s;
        settings.choice = NULL;
        p->selected = s->kind == RV_SCREEN_KIND_DYNAMIC_LIST && s->dynamic.initial
                          ? s->dynamic.initial(&settings.ctx) : 0;
        return settings_refresh(p);
    }
    if (!settings.host || settings.host != self)
        return RV_PANEL_CLOSE;
    if (event == RV_PANEL_DISPOSE) {
        settings_close_page();
        settings.host = NULL;
        return RV_PANEL_CLOSE;
    }
    if (event == RV_PANEL_BACK)
        return settings_back(p);
    if ((u32)arg >= (u32)p->count)
        return RV_PANEL_UNAVAILABLE;
    if (event == RV_PANEL_ROW)
        settings_row(p, arg);
    else if (event == RV_PANEL_SELECT)
        return settings_select(p, arg);
    else if (event == RV_PANEL_HOLD && settings.ctx.row < 0 && !settings.choice &&
             settings.page->context_count) {
        settings.ctx.row = arg;
        p->selected = 0;
        return settings_refresh(p);
    }
    return RV_PANEL_OK;
}

#include "wf_app_settings_priv.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define WF_UPDATE_ENTER_GUARD_MS 700u

static const WfMsg states[] = {MSG_UPDATE_IDLE, MSG_UPDATE_CHECKING,
        MSG_UPDATE_CURRENT, MSG_UPDATE_AVAILABLE, MSG_UPDATE_NO_RELEASE,
        MSG_UPDATE_LIMITED, MSG_UPDATE_UNAVAILABLE, MSG_UPDATE_UNAVAILABLE,
        MSG_UPDATE_THROTTLED, MSG_UPDATE_SIGNED_MANIFEST,
        MSG_UPDATE_DOWNLOADING, MSG_UPDATE_DOWNLOADED,
        MSG_UPDATE_DOWNLOAD_FAILED, MSG_UPDATE_CANCELLED};
static size_t visible_rows(const WfApp *app, WfMsg rows[13])
{
	size_t n = 0;
	WfUpdateState state = app->update_result.state;
	rows[n++] = MSG_UPDATE_AUTO;
	if (app->update_request && state != WF_UPDATE_CHECKING &&
	        state != WF_UPDATE_DOWNLOADING) {
		rows[n++] = MSG_UPDATE_MANUAL;
	}
	rows[n++] = MSG_UPDATE_VERSION;
	rows[n++] = MSG_UPDATE_RESULT;
	if (app->update_result.latest[0]) {
		rows[n++] = MSG_UPDATE_LATEST;
	}
	if (app->update_apply) {
		rows[n++] = MSG_UPDATE_AUTO_DOWNLOAD;
	}
	if (app->update_download && state == WF_UPDATE_SIGNED_MANIFEST) {
		rows[n++] = MSG_UPDATE_DOWNLOAD_PORTABLE;
		rows[n++] = MSG_UPDATE_DOWNLOAD_INSTALLER;
	}
	if (app->update_cancel && state == WF_UPDATE_DOWNLOADING) {
		rows[n++] = MSG_UPDATE_CANCEL;
	}
	if (app->update_apply && state == WF_UPDATE_DOWNLOADED) {
		rows[n++] = MSG_UPDATE_APPLY_NOW;
		rows[n++] = MSG_UPDATE_APPLY_EXIT;
	}
	if (app->update_apply && app->update_pending) {
		rows[n++] = MSG_UPDATE_DEFER;
	}
	if (app->update_apply_status) {
		rows[n++] = MSG_UPDATE_LAST_APPLY;
	}
	return n;
}
static WfMsg selected_row(const WfApp *app, size_t i)
{
	WfMsg rows[13];
	return i < visible_rows(app, rows) ? rows[i] : WF_MSG_COUNT;
}
static size_t count(const WfApp *app)
{
	WfMsg rows[13];
	return visible_rows(app, rows);
}
static void row(const WfApp *app, size_t i, WfSetRow *out)
{
	WfMsg id = selected_row(app, i);
	memset(out, 0, sizeof *out);
	if (id == WF_MSG_COUNT) {
		return;
	}
	snprintf(out->label, sizeof out->label, "%s", wf_msg(id));
	const char *value = "";
	switch (id) {
	case MSG_UPDATE_AUTO:
	case MSG_UPDATE_AUTO_DOWNLOAD:
		out->cycle = out->toggle = true;
		out->enabled = id == MSG_UPDATE_AUTO
		        ? app->settings.draft.update_checks != 0
		        : app->settings.draft.update_auto_download != 0;
		value = wf_msg(out->enabled ? MSG_COMMON_ON : MSG_COMMON_OFF);
		break;
	case MSG_UPDATE_VERSION:
		value = app->version ? app->version : "?";
		break;
	case MSG_UPDATE_RESULT: {
		unsigned state = (unsigned)app->update_result.state;
		value = wf_msg(states[state < sizeof states / sizeof states[0]
		                ? state
		                : WF_UPDATE_UNAVAILABLE]);
		if (state == WF_UPDATE_DOWNLOADING) {
			snprintf(out->value, sizeof out->value, "%s %u%%",
			        value, app->update_progress);
			return;
		}
		break;
	}
	case MSG_UPDATE_LATEST: value = app->update_result.latest; break;
	case MSG_UPDATE_APPLY_EXIT:
		if (app->update_pending) {
			value = wf_msg(MSG_UPDATE_SCHEDULED);
		}
		break;
	case MSG_UPDATE_LAST_APPLY:
		value = wf_msg(app->update_apply_status);
		break;
	default: break;
	}
	snprintf(out->value, sizeof out->value, "%s", value);
}
static void retain_selection(WfApp *app, WfMsg selected)
{
	WfMsg rows[13];
	size_t n = visible_rows(app, rows);
	size_t fallback = 0;
	for (size_t i = 0; i < n; i++) {
		if (rows[i] == selected) {
			app->settings.item = i;
			wf_set_scroll_fit(app);
			return;
		}
		if (rows[i] == MSG_UPDATE_RESULT ||
		        rows[i] == MSG_UPDATE_CANCEL) {
			fallback = i;
		}
	}
	app->settings.item = fallback;
	wf_set_scroll_fit(app);
}
static WfAction event(WfApp *app, const WfEvent *ev)
{
	if (!((ev->type == WF_EV_KEY && ev->key == WF_KEY_ENTER) ||
	            (ev->type == WF_EV_CHAR && ev->ch == ' '))) {
		return WF_ACT_NONE;
	}
	WfMsg id = selected_row(app, app->settings.item);
	switch (id) {
	case MSG_UPDATE_AUTO:
		app->settings.draft.update_checks =
		        !app->settings.draft.update_checks;
		app->settings.draft.update_consent = 1;
		break;
	case MSG_UPDATE_MANUAL:
		if (app->update_request(app->update_context, true) == WF_OK) {
			app->update_result.state = WF_UPDATE_CHECKING;
		}
		break;
	case MSG_UPDATE_DOWNLOAD_PORTABLE:
	case MSG_UPDATE_DOWNLOAD_INSTALLER: {
		WfUpdateOperation op = id == MSG_UPDATE_DOWNLOAD_PORTABLE
		        ? WF_UPDATE_DOWNLOAD_PORTABLE
		        : WF_UPDATE_DOWNLOAD_INSTALLER;
		if (app->update_download(app->update_context, op) == WF_OK) {
			app->update_progress = 0;
			app->update_result.state = WF_UPDATE_DOWNLOADING;
		}
		break;
	}
	case MSG_UPDATE_CANCEL: app->update_cancel(app->update_context); break;
	case MSG_UPDATE_APPLY_NOW:
	case MSG_UPDATE_APPLY_EXIT:
	case MSG_UPDATE_DEFER:
		if (!app->update_apply(app->update_context,
		            id == MSG_UPDATE_DEFER               ? 0
		                    : id == MSG_UPDATE_APPLY_NOW ? 1
		                                                 : 2)) {
			wf_app_set_msg(app, wf_msg(MSG_UPDATE_APPLY_BLOCKED));
		}
		break;
	case MSG_UPDATE_AUTO_DOWNLOAD:
		app->settings.draft.update_auto_download =
		        !app->settings.draft.update_auto_download;
		break;
	default: return WF_ACT_NONE;
	}
	retain_selection(app, id);
	return WF_ACT_REDRAW;
}

static const char *help(const WfApp *app)
{
	return app->update_result.state == WF_UPDATE_AVAILABLE ||
	                app->update_result.state == WF_UPDATE_SIGNED_MANIFEST ||
	                app->update_result.state == WF_UPDATE_DOWNLOADED
	        ? WF_UPDATE_RELEASES
	        : NULL;
}
static WfMsg hint(const WfApp *app)
{
	(void)app;
	return MSG_UPDATE_SETTINGS_HINT;
}
const WfSetPage WF_SETPAGE_UPDATES = {count, row, event, help, hint};

void wf_app_update_consent_begin(WfApp *app)
{
	app->update_prompted = true;
	app->update_choice = false;
	app->mode = &WF_MODE_UPDATE_CONSENT;
}
void wf_app_update_complete(WfApp *app, const WfUpdateResult *result)
{
	const bool showing = app->mode == &WF_MODE_SETTINGS &&
	        wf_set_page_of(app) == &WF_SETPAGE_UPDATES;
	WfMsg selected =
	        showing ? selected_row(app, app->settings.item) : WF_MSG_COUNT;
	app->update_result = *result;
	if (showing) {
		retain_selection(app, selected);
	}
	if (result->state == WF_UPDATE_AVAILABLE ||
	        result->state == WF_UPDATE_SIGNED_MANIFEST) {
		wf_app_set_msg(app, wf_msg(MSG_UPDATE_AVAILABLE));
	}
}
static void draw(const WfApp *app, WfFrame *f)
{
	const WfThemeStyles *th = wf_theme_styles();
	wf_frame_fill(f, 0, 0, f->cols, f->rows, ' ', &th->base);
	const WfMsg lines[] = {MSG_UPDATE_ASK, MSG_UPDATE_PRIVACY,
	        MSG_UPDATE_MANUAL_ONLY, MSG_UPDATE_CHANGE_LATER};
	for (int i = 0; i < 4; i++) {
		if (i + 1 < f->rows) {
			wf_app_put_fit(f, 1, i + 1, wf_msg(lines[i]),
			        i ? &th->base : &th->accent, f->cols - 2);
		}
	}
	for (int i = 0; i < 2; i++) {
		if (i + 6 < f->rows) {
			wf_app_put_fit(f, 1, i + 6,
			        wf_msg(i ? MSG_UPDATE_NOT_NOW
			                 : MSG_UPDATE_ENABLE),
			        app->update_choice == (i == 0) ? &th->selection
			                                       : &th->base,
			        f->cols - 2);
		}
	}
	if (f->rows > 10) {
		wf_app_put_fit(f, 1, f->rows - 2, wf_msg(MSG_UPDATE_HINT),
		        &th->dim, f->cols - 2);
	}
}
static WfAction consent(WfApp *app, const WfEvent *ev)
{
	if (ev->type != WF_EV_KEY) {
		return WF_ACT_NONE;
	}
	if (ev->key == WF_KEY_UP || ev->key == WF_KEY_DOWN) {
		if (app->cols < 60 || app->rows < 11) {
			return WF_ACT_NONE;
		}
		app->update_choice = !app->update_choice;
		return WF_ACT_REDRAW;
	}
	if (ev->key != WF_KEY_ENTER && ev->key != WF_KEY_ESC) {
		return WF_ACT_NONE;
	}
	WfConfig *draft = app->config ? malloc(sizeof *draft) : NULL;
	if (draft) {
		*draft = *app->config;
		draft->update_consent = 1;
		draft->update_checks = ev->key != WF_KEY_ESC &&
		        app->update_choice && app->cols >= 60 &&
		        app->rows >= 11;
		char why[96];
		if (!wf_app_settings_commit(
		            app, draft, false, why, sizeof why)) {
			char text[256];
			(void)wf_msgf(text, sizeof text, MSG_SETTINGS_NOT_SAVED,
			        &WF_ARG_S(why), 1);
			wf_app_set_msg(app, text);
		}
		free(draft);
	} else {
		wf_app_set_msg(app, wf_msg(MSG_UPDATE_SAVE_FAILED));
	}
	app->mode = &WF_MODE_NORMAL;
	app->flush_input = true;
	app->enter_guard_until = app->now_ms + WF_UPDATE_ENTER_GUARD_MS;
	return WF_ACT_REDRAW;
}
const WfMode WF_MODE_UPDATE_CONSENT = {"UPDATE_CONSENT", draw, consent};

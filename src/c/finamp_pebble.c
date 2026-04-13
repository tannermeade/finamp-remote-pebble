#include <pebble.h>
#include <string.h>
#include <time.h>

#define KEY_COMMAND 0
#define KEY_DATA 1
#define KEY_INDEX 2

#define PAGE_SIZE 25
#define MAX_ITEMS 140
#define MAX_SONGS 140
#define MAX_TITLE_LEN 48

static char s_item_titles[MAX_ITEMS][MAX_TITLE_LEN + 1];
static int s_num_items = 0;

static char s_song_titles[MAX_SONGS][MAX_TITLE_LEN + 1];
static int s_num_songs = 0;

static int s_browse_offset = 0;
static bool s_has_more_items = true;
static char s_current_browse_type[16] = "ALBUM";

static int s_song_offset = 0;
static bool s_has_more_songs = true;
static char s_current_parent_name[64] = "";

enum Command
{
  CMD_REQUEST_ALBUMS = 1,
  CMD_REQUEST_PLAYLISTS = 7,
  CMD_REQUEST_ARTISTS = 8,
  CMD_REQUEST_GENRES = 9,
  CMD_OPEN_SONGS = 10,
  CMD_LOAD_MORE_SONGS = 11,
  CMD_PLAY_ALL = 12,
  CMD_PLAY_SONG = 13,
  CMD_PAUSE = 3,
  CMD_NEXT = 4,
  CMD_PREV = 5,
  CMD_REQUEST_NOWPLAYING = 6,
  CMD_HELLO_TEST = 99
};

static Window *s_main_window;
static MenuLayer *s_main_menu_layer;
static TextLayer *s_main_status_layer;

static Window *s_browse_window;
static MenuLayer *s_browse_menu_layer;
static TextLayer *s_browse_status_layer;

static Window *s_songs_window;
static MenuLayer *s_songs_menu_layer;
static TextLayer *s_songs_header_layer;

static Window *s_nowplaying_window;
static TextLayer *s_np_title_layer;
static TextLayer *s_np_artist_layer;
static TextLayer *s_np_time_layer;
static Layer *s_progress_bar_layer;

static TextLayer *s_btn_prev_layer;
static TextLayer *s_btn_pause_layer;
static TextLayer *s_btn_next_layer;

static AppTimer *s_progress_timer = NULL;

static int s_current_pos = 0;
static int s_duration = 0;
static bool s_is_playing = false;

static char s_time_buffer[32];

static time_t s_last_update_time = 0;
static int s_last_received_pos = 0;

static char s_received_copy[2048];
static char s_status_buffer[64];

static bool s_expecting_browse_list = false;
static bool s_expecting_songs_list = false;
static bool s_nowplaying_active = false;

// --------------------------------------------------
// Forward declarations
// --------------------------------------------------
static uint16_t menu_get_num_sections_callback(MenuLayer *menu_layer, void *data);
static void nowplaying_progress_timer_callback(void *data);
static void progress_bar_update_proc(Layer *layer, GContext *ctx);

// --------------------------------------------------
// Messaging
// --------------------------------------------------
static void send_message(uint8_t cmd, int32_t index, const char *text)
{
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK)
    return;

  dict_write_uint32(iter, KEY_COMMAND, cmd);
  if (index >= 0)
    dict_write_int32(iter, KEY_INDEX, index);
  if (text)
    dict_write_cstring(iter, KEY_DATA, text);

  app_message_outbox_send();
}

// --------------------------------------------------
// Inbox callbacks
// --------------------------------------------------
static void inbox_received_callback(DictionaryIterator *iterator, void *context)
{
  Tuple *data_t = dict_find(iterator, KEY_DATA);
  if (!data_t || data_t->type != TUPLE_CSTRING)
    return;

  const char *received = data_t->value->cstring;

  if (strncmp(received, "Error:", 6) == 0)
  {
    if (s_main_status_layer)
      text_layer_set_text(s_main_status_layer, received);
    if (s_browse_status_layer)
      text_layer_set_text(s_browse_status_layer, received);
    if (s_songs_header_layer)
      text_layer_set_text(s_songs_header_layer, received);
    if (s_np_time_layer)
      text_layer_set_text(s_np_time_layer, received);
    return;
  }

  if (strncmp(received, "NOWPLAYING|", 11) == 0)
  {
    strncpy(s_received_copy, received + 11, sizeof(s_received_copy) - 1);
    s_received_copy[sizeof(s_received_copy) - 1] = '\0';

    char *title = s_received_copy;
    char *artist = strchr(title, '|');
    if (artist)
      *artist++ = '\0';
    char *pos_str = artist ? strchr(artist, '|') : NULL;
    if (pos_str)
      *pos_str++ = '\0';
    char *dur_str = pos_str ? strchr(pos_str, '|') : NULL;
    if (dur_str)
      *dur_str++ = '\0';
    char *playing_str = dur_str ? strchr(dur_str, '|') : NULL;
    if (playing_str)
      *playing_str++ = '\0';

    if (title && artist && pos_str && dur_str && playing_str)
    {
      if (s_np_title_layer)
        text_layer_set_text(s_np_title_layer, title);
      if (s_np_artist_layer)
        text_layer_set_text(s_np_artist_layer, artist);

      s_current_pos = atoi(pos_str);
      s_duration = atoi(dur_str);
      s_is_playing = (atoi(playing_str) == 1);

      s_last_received_pos = s_current_pos;
      s_last_update_time = time(NULL);

      if (s_progress_timer)
        app_timer_cancel(s_progress_timer);
      nowplaying_progress_timer_callback(NULL);
      s_progress_timer = app_timer_register(1000, nowplaying_progress_timer_callback, NULL);
    }
    return;
  }

  // === BROWSE LIST – NEW HEADER STYLE ===
  if (s_expecting_browse_list)
  {
    s_expecting_browse_list = false;
    if (strncmp(received, "ALBUMLIST|", 10) == 0)
    {
      strncpy(s_received_copy, received + 10, sizeof(s_received_copy) - 1);
      s_received_copy[sizeof(s_received_copy) - 1] = '\0';

      char *p = s_received_copy;
      char *sep = strstr(p, "~~");
      if (sep)
      {
        *sep = '\0';
        s_has_more_items = (atoi(p) == 1);
        p = sep + 2;
      }
      else
        s_has_more_items = false;

      while (p && *p && s_num_items < MAX_ITEMS)
      {
        sep = strstr(p, "~~");
        if (sep)
          *sep = '\0';
        char *last_pipe = strrchr(p, '|');
        if (last_pipe)
          *last_pipe = '\0';
        if (strlen(p) > 0)
        {
          strncpy(s_item_titles[s_num_items], p, MAX_TITLE_LEN);
          s_item_titles[s_num_items][MAX_TITLE_LEN] = '\0';
          s_num_items++;
        }
        p = sep ? sep + 2 : NULL;
      }
    }

    if (s_browse_menu_layer)
      menu_layer_reload_data(s_browse_menu_layer);

    if (s_browse_status_layer)
    {
      const char *typeName = "Items";
      if (strcmp(s_current_browse_type, "ALBUM") == 0)
        typeName = "Albums";
      else if (strcmp(s_current_browse_type, "PLAYLIST") == 0)
        typeName = "Playlists";
      else if (strcmp(s_current_browse_type, "ARTIST") == 0)
        typeName = "Artists";
      else if (strcmp(s_current_browse_type, "GENRE") == 0)
        typeName = "Genres";

      if (s_has_more_items)
        snprintf(s_status_buffer, sizeof(s_status_buffer), "%s (%d)", typeName, s_num_items);
      else
        snprintf(s_status_buffer, sizeof(s_status_buffer), "All %s (%d)", typeName, s_num_items);

      text_layer_set_text(s_browse_status_layer, s_status_buffer);
    }
    return;
  }

  // === SONGS LIST – SIMILAR HEADER STYLE ===
  if (s_expecting_songs_list)
  {
    s_expecting_songs_list = false;

    if (strncmp(received, "SONGLIST|", 9) == 0)
    {
      strncpy(s_received_copy, received + 9, sizeof(s_received_copy) - 1);
      s_received_copy[sizeof(s_received_copy) - 1] = '\0';

      char *p = s_received_copy;

      // parent name
      char *nameEnd = strchr(p, '|');
      if (nameEnd)
      {
        *nameEnd = '\0';
        strncpy(s_current_parent_name, p, sizeof(s_current_parent_name) - 1);
        s_current_parent_name[sizeof(s_current_parent_name) - 1] = '\0';
        p = nameEnd + 1;
      }

      // has_more flag
      char *sep = strstr(p, "~~");
      if (sep)
      {
        *sep = '\0';
        s_has_more_songs = (atoi(p) == 1);
        p = sep + 2;
      }
      else
        s_has_more_songs = false;

      // append (keeps previous pages)
      if (s_song_offset == 0)
        s_num_songs = 0;

      while (p && *p && s_num_songs < MAX_SONGS)
      {
        sep = strstr(p, "~~");
        if (sep)
          *sep = '\0';
        char *last_pipe = strrchr(p, '|');
        if (last_pipe)
          *last_pipe = '\0';
        if (strlen(p) > 0)
        {
          strncpy(s_song_titles[s_num_songs], p, MAX_TITLE_LEN);
          s_song_titles[s_num_songs][MAX_TITLE_LEN] = '\0';
          s_num_songs++;
        }
        p = sep ? sep + 2 : NULL;
      }
    }

    if (s_songs_menu_layer)
      menu_layer_reload_data(s_songs_menu_layer);

    // NEW: song list header now shows name + count (exactly like browse)
    if (s_songs_header_layer)
    {
      if (s_has_more_songs)
        snprintf(s_status_buffer, sizeof(s_status_buffer), "%s (%d)", s_current_parent_name, s_num_songs);
      else
        snprintf(s_status_buffer, sizeof(s_status_buffer), "All %s (%d)", s_current_parent_name, s_num_songs);

      text_layer_set_text(s_songs_header_layer, s_status_buffer);
    }
    return;
  }
}

static void inbox_dropped_callback(AppMessageResult reason, void *context)
{
  const char *msg = "Message dropped";
  if (s_main_status_layer)
    text_layer_set_text(s_main_status_layer, msg);
  if (s_browse_status_layer)
    text_layer_set_text(s_browse_status_layer, msg);
  if (s_songs_header_layer)
    text_layer_set_text(s_songs_header_layer, msg);
  if (s_np_time_layer)
    text_layer_set_text(s_np_time_layer, msg);
}

static void outbox_failed_callback(DictionaryIterator *iterator, AppMessageResult reason, void *context)
{
  const char *msg = "Send failed";
  if (s_main_status_layer)
    text_layer_set_text(s_main_status_layer, msg);
  if (s_browse_status_layer)
    text_layer_set_text(s_browse_status_layer, msg);
  if (s_songs_header_layer)
    text_layer_set_text(s_songs_header_layer, msg);
  if (s_np_time_layer)
    text_layer_set_text(s_np_time_layer, msg);
}

// --------------------------------------------------
// Shared menu callbacks
// --------------------------------------------------
static uint16_t menu_get_num_sections_callback(MenuLayer *menu_layer, void *data) { return 1; }

// --------------------------------------------------
// Main menu, browse, songs, nowplaying – unchanged from last working version
// (the rest of the file is identical to the one that compiled successfully)
static uint16_t main_menu_get_num_rows_callback(MenuLayer *menu_layer, uint16_t section_index, void *data) { return 6; }

static void main_menu_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data)
{
  const char *labels[] = {"Browse Albums", "Browse Playlists", "Browse Artists", "Browse Genres", "Now Playing", "Hello Test"};
  menu_cell_basic_draw(ctx, cell_layer, labels[cell_index->row], NULL, NULL);
}

static void main_menu_select_callback(MenuLayer *menu_layer, MenuIndex *cell_index, void *data)
{
  s_browse_offset = 0;
  s_num_items = 0;
  s_has_more_items = true;
  s_expecting_browse_list = true;

  switch (cell_index->row)
  {
  case 0:
    strcpy(s_current_browse_type, "ALBUM");
    if (!window_is_loaded(s_browse_window))
      window_stack_push(s_browse_window, true);
    text_layer_set_text(s_browse_status_layer, "Requesting albums...");
    send_message(CMD_REQUEST_ALBUMS, 0, NULL);
    break;
  case 1:
    strcpy(s_current_browse_type, "PLAYLIST");
    if (!window_is_loaded(s_browse_window))
      window_stack_push(s_browse_window, true);
    text_layer_set_text(s_browse_status_layer, "Requesting playlists...");
    send_message(CMD_REQUEST_PLAYLISTS, 0, NULL);
    break;
  case 2:
    strcpy(s_current_browse_type, "ARTIST");
    if (!window_is_loaded(s_browse_window))
      window_stack_push(s_browse_window, true);
    text_layer_set_text(s_browse_status_layer, "Requesting artists...");
    send_message(CMD_REQUEST_ARTISTS, 0, NULL);
    break;
  case 3:
    strcpy(s_current_browse_type, "GENRE");
    if (!window_is_loaded(s_browse_window))
      window_stack_push(s_browse_window, true);
    text_layer_set_text(s_browse_status_layer, "Requesting genres...");
    send_message(CMD_REQUEST_GENRES, 0, NULL);
    break;
  case 4:
    if (!window_is_loaded(s_nowplaying_window))
      window_stack_push(s_nowplaying_window, true);
    send_message(CMD_REQUEST_NOWPLAYING, -1, NULL);
    break;
  case 5:
    send_message(CMD_HELLO_TEST, -1, "Hello from Pebble!");
    break;
  }
}

static void main_window_load(Window *window)
{
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_main_status_layer = text_layer_create(GRect(0, 0, bounds.size.w, 32));
  text_layer_set_text(s_main_status_layer, "Finamp Pebble - Ready");
  text_layer_set_text_alignment(s_main_status_layer, GTextAlignmentCenter);
  layer_add_child(root, text_layer_get_layer(s_main_status_layer));

  s_main_menu_layer = menu_layer_create(GRect(0, 34, bounds.size.w, bounds.size.h - 34));
  menu_layer_set_click_config_onto_window(s_main_menu_layer, window);
  menu_layer_set_callbacks(s_main_menu_layer, NULL, (MenuLayerCallbacks){
                                                        .get_num_sections = menu_get_num_sections_callback,
                                                        .get_num_rows = main_menu_get_num_rows_callback,
                                                        .draw_row = main_menu_draw_row_callback,
                                                        .select_click = main_menu_select_callback,
                                                    });
  layer_add_child(root, menu_layer_get_layer(s_main_menu_layer));
}

static void main_window_unload(Window *window)
{
  menu_layer_destroy(s_main_menu_layer);
  text_layer_destroy(s_main_status_layer);
}

// Browse window (unchanged)
static uint16_t browse_get_num_rows_callback(MenuLayer *menu_layer, uint16_t section_index, void *data)
{
  uint16_t rows = s_num_items;
  if (s_has_more_items && s_num_items < MAX_ITEMS)
    rows++;
  return rows;
}

static void browse_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data)
{
  if (cell_index->row < s_num_items)
    menu_cell_basic_draw(ctx, cell_layer, s_item_titles[cell_index->row], NULL, NULL);
  else
    menu_cell_basic_draw(ctx, cell_layer, "Load More…", NULL, NULL);
}

static void browse_select_callback(MenuLayer *menu_layer, MenuIndex *cell_index, void *data)
{
  if (cell_index->row < s_num_items)
  {
    s_song_offset = 0;
    s_num_songs = 0;
    s_has_more_songs = true;
    s_expecting_songs_list = true;
    if (!window_is_loaded(s_songs_window))
      window_stack_push(s_songs_window, true);
    send_message(CMD_OPEN_SONGS, cell_index->row, NULL);
    if (s_songs_header_layer)
      text_layer_set_text(s_songs_header_layer, "Loading songs...");
  }
  else
  {
    if (s_num_items >= MAX_ITEMS)
    {
      if (s_browse_status_layer)
        text_layer_set_text(s_browse_status_layer, "Max items loaded");
      return;
    }
    s_browse_offset = s_num_items;
    s_expecting_browse_list = true;
    uint8_t cmd = CMD_REQUEST_ALBUMS;
    if (strcmp(s_current_browse_type, "PLAYLIST") == 0)
      cmd = CMD_REQUEST_PLAYLISTS;
    else if (strcmp(s_current_browse_type, "ARTIST") == 0)
      cmd = CMD_REQUEST_ARTISTS;
    else if (strcmp(s_current_browse_type, "GENRE") == 0)
      cmd = CMD_REQUEST_GENRES;
    send_message(cmd, s_browse_offset, NULL);
    if (s_browse_status_layer)
      text_layer_set_text(s_browse_status_layer, "Loading more...");
  }
}

static void browse_window_load(Window *window)
{
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_browse_status_layer = text_layer_create(GRect(0, 0, bounds.size.w, 32));
  text_layer_set_text(s_browse_status_layer, "Browse Library");
  text_layer_set_text_alignment(s_browse_status_layer, GTextAlignmentCenter);
  layer_add_child(root, text_layer_get_layer(s_browse_status_layer));

  s_browse_menu_layer = menu_layer_create(GRect(0, 32, bounds.size.w, bounds.size.h - 32));
  menu_layer_set_click_config_onto_window(s_browse_menu_layer, window);
  menu_layer_set_callbacks(s_browse_menu_layer, NULL, (MenuLayerCallbacks){
                                                          .get_num_sections = menu_get_num_sections_callback,
                                                          .get_num_rows = browse_get_num_rows_callback,
                                                          .draw_row = browse_draw_row_callback,
                                                          .select_click = browse_select_callback,
                                                      });
  layer_add_child(root, menu_layer_get_layer(s_browse_menu_layer));
}

static void browse_window_unload(Window *window)
{
  menu_layer_destroy(s_browse_menu_layer);
  text_layer_destroy(s_browse_status_layer);
}

// Songs window (header now uses count)
static uint16_t songs_get_num_rows_callback(MenuLayer *menu_layer, uint16_t section_index, void *data)
{
  uint16_t rows = s_num_songs + 1;
  if (s_has_more_songs && s_num_songs < MAX_SONGS)
    rows++;
  return rows;
}

static void songs_draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index, void *data)
{
  if (cell_index->row == 0)
  {
    char buf[80];
    snprintf(buf, sizeof(buf), "Play %s", s_current_parent_name);
    menu_cell_basic_draw(ctx, cell_layer, buf, NULL, NULL);
  }
  else if (cell_index->row <= s_num_songs)
  {
    menu_cell_basic_draw(ctx, cell_layer, s_song_titles[cell_index->row - 1], NULL, NULL);
  }
  else
  {
    menu_cell_basic_draw(ctx, cell_layer, "Load More Songs…", NULL, NULL);
  }
}

static void songs_select_callback(MenuLayer *menu_layer, MenuIndex *cell_index, void *data)
{
  if (cell_index->row == 0)
  {
    send_message(CMD_PLAY_ALL, -1, NULL);
    if (!window_is_loaded(s_nowplaying_window))
      window_stack_push(s_nowplaying_window, true);
  }
  else if (cell_index->row <= s_num_songs)
  {
    int32_t songIndex = cell_index->row - 1;
    send_message(CMD_PLAY_SONG, songIndex, NULL);
    if (!window_is_loaded(s_nowplaying_window))
      window_stack_push(s_nowplaying_window, true);
  }
  else
  {
    if (s_num_songs >= MAX_SONGS)
    {
      if (s_songs_header_layer)
        text_layer_set_text(s_songs_header_layer, "Max songs loaded");
      return;
    }
    s_song_offset = s_num_songs;
    s_expecting_songs_list = true;
    send_message(CMD_LOAD_MORE_SONGS, s_song_offset, NULL);
    if (s_songs_header_layer)
      text_layer_set_text(s_songs_header_layer, "Loading more songs...");
  }
}

static void songs_window_load(Window *window)
{
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_songs_header_layer = text_layer_create(GRect(0, 0, bounds.size.w, 32));
  text_layer_set_text(s_songs_header_layer, "Songs");
  text_layer_set_text_alignment(s_songs_header_layer, GTextAlignmentCenter);
  layer_add_child(root, text_layer_get_layer(s_songs_header_layer));

  s_songs_menu_layer = menu_layer_create(GRect(0, 32, bounds.size.w, bounds.size.h - 32));
  menu_layer_set_click_config_onto_window(s_songs_menu_layer, window);
  menu_layer_set_callbacks(s_songs_menu_layer, NULL, (MenuLayerCallbacks){
                                                         .get_num_sections = menu_get_num_sections_callback,
                                                         .get_num_rows = songs_get_num_rows_callback,
                                                         .draw_row = songs_draw_row_callback,
                                                         .select_click = songs_select_callback,
                                                     });
  layer_add_child(root, menu_layer_get_layer(s_songs_menu_layer));
}

static void songs_window_unload(Window *window)
{
  menu_layer_destroy(s_songs_menu_layer);
  text_layer_destroy(s_songs_header_layer);
  s_songs_header_layer = NULL;
}

// Progress bar & Now Playing (unchanged)
static void progress_bar_update_proc(Layer *layer, GContext *ctx)
{
  GRect bounds = layer_get_bounds(layer);

  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_rect(ctx, GRect(4, 4, bounds.size.w - 8, 10));

  if (s_duration > 0)
  {
    uint32_t progress_width = ((uint32_t)s_current_pos * (bounds.size.w - 16)) / (uint32_t)s_duration;
    graphics_context_set_fill_color(ctx, GColorBlack);
    graphics_fill_rect(ctx, GRect(8, 6, progress_width, 6), 0, GCornerNone);
  }
}

static void nowplaying_progress_timer_callback(void *data)
{
  if (!s_nowplaying_active || !s_np_time_layer)
    return;

  if (s_is_playing)
  {
    time_t now = time(NULL);
    int elapsed = (int)(now - s_last_update_time);
    s_current_pos = s_last_received_pos + elapsed;
    if (s_current_pos > s_duration)
      s_current_pos = s_duration;
  }

  int pos_min = s_current_pos / 60;
  int pos_sec = s_current_pos % 60;
  int dur_min = s_duration / 60;
  int dur_sec = s_duration % 60;

  snprintf(s_time_buffer, sizeof(s_time_buffer), "%d:%02d / %d:%02d",
           pos_min, pos_sec, dur_min, dur_sec);

  text_layer_set_text(s_np_time_layer, s_time_buffer);

  if (s_progress_bar_layer)
    layer_mark_dirty(s_progress_bar_layer);

  s_progress_timer = app_timer_register(1000, nowplaying_progress_timer_callback, NULL);
}

static void nowplaying_prev_click_handler(ClickRecognizerRef recognizer, void *context)
{
  send_message(CMD_PREV, -1, NULL);
}

static void nowplaying_pause_click_handler(ClickRecognizerRef recognizer, void *context)
{
  send_message(CMD_PAUSE, -1, NULL);
}

static void nowplaying_next_click_handler(ClickRecognizerRef recognizer, void *context)
{
  send_message(CMD_NEXT, -1, NULL);
}

static void nowplaying_click_config_provider(void *context)
{
  window_single_click_subscribe(BUTTON_ID_UP, nowplaying_prev_click_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, nowplaying_pause_click_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, nowplaying_next_click_handler);
}

static void nowplaying_window_load(Window *window)
{
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_np_title_layer = text_layer_create(GRect(0, 4, bounds.size.w, 30));
  text_layer_set_text(s_np_title_layer, "Now Playing");
  text_layer_set_text_alignment(s_np_title_layer, GTextAlignmentCenter);
  text_layer_set_font(s_np_title_layer, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  layer_add_child(root, text_layer_get_layer(s_np_title_layer));

  s_np_artist_layer = text_layer_create(GRect(0, 35, bounds.size.w, 24));
  text_layer_set_text(s_np_artist_layer, "Artist");
  text_layer_set_text_alignment(s_np_artist_layer, GTextAlignmentCenter);
  text_layer_set_font(s_np_artist_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18));
  layer_add_child(root, text_layer_get_layer(s_np_artist_layer));

  s_progress_bar_layer = layer_create(GRect(0, 64, bounds.size.w, 20));
  layer_set_update_proc(s_progress_bar_layer, progress_bar_update_proc);
  layer_add_child(root, s_progress_bar_layer);

  s_np_time_layer = text_layer_create(GRect(4, 75, bounds.size.w - 8, 22));
  text_layer_set_text_alignment(s_np_time_layer, GTextAlignmentCenter);
  text_layer_set_text(s_np_time_layer, "0:00 / 0:00");
  text_layer_set_font(s_np_time_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
  text_layer_set_text_color(s_np_time_layer, GColorBlack);
  text_layer_set_background_color(s_np_time_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_np_time_layer));

  s_btn_prev_layer = text_layer_create(GRect(115, 110, 30, 20));
  text_layer_set_text(s_btn_prev_layer, "PREV");
  text_layer_set_text_alignment(s_btn_prev_layer, GTextAlignmentRight);
  text_layer_set_font(s_btn_prev_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_background_color(s_btn_prev_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_btn_prev_layer));

  s_btn_pause_layer = text_layer_create(GRect(110, 130, 35, 20));
  text_layer_set_text(s_btn_pause_layer, "PAUSE");
  text_layer_set_text_alignment(s_btn_pause_layer, GTextAlignmentRight);
  text_layer_set_font(s_btn_pause_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_background_color(s_btn_pause_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_btn_pause_layer));

  s_btn_next_layer = text_layer_create(GRect(115, 150, 30, 20));
  text_layer_set_text(s_btn_next_layer, "NEXT");
  text_layer_set_text_alignment(s_btn_next_layer, GTextAlignmentRight);
  text_layer_set_font(s_btn_next_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_background_color(s_btn_next_layer, GColorClear);
  layer_add_child(root, text_layer_get_layer(s_btn_next_layer));

  s_nowplaying_active = true;
  window_set_click_config_provider(window, nowplaying_click_config_provider);

  send_message(CMD_REQUEST_NOWPLAYING, -1, NULL);
}

static void nowplaying_window_unload(Window *window)
{
  s_nowplaying_active = false;

  if (s_progress_timer)
  {
    app_timer_cancel(s_progress_timer);
    s_progress_timer = NULL;
  }

  if (s_np_title_layer)
    text_layer_destroy(s_np_title_layer);
  if (s_np_artist_layer)
    text_layer_destroy(s_np_artist_layer);
  if (s_np_time_layer)
    text_layer_destroy(s_np_time_layer);
  if (s_progress_bar_layer)
    layer_destroy(s_progress_bar_layer);
  if (s_btn_prev_layer)
    text_layer_destroy(s_btn_prev_layer);
  if (s_btn_pause_layer)
    text_layer_destroy(s_btn_pause_layer);
  if (s_btn_next_layer)
    text_layer_destroy(s_btn_next_layer);

  s_np_title_layer = NULL;
  s_np_artist_layer = NULL;
  s_np_time_layer = NULL;
  s_progress_bar_layer = NULL;
  s_btn_prev_layer = NULL;
  s_btn_pause_layer = NULL;
  s_btn_next_layer = NULL;
}

// --------------------------------------------------
// App lifecycle
// --------------------------------------------------
static void init(void)
{
  s_main_window = window_create();
  window_set_window_handlers(s_main_window, (WindowHandlers){
                                                .load = main_window_load,
                                                .unload = main_window_unload,
                                            });

  s_browse_window = window_create();
  window_set_window_handlers(s_browse_window, (WindowHandlers){
                                                  .load = browse_window_load,
                                                  .unload = browse_window_unload,
                                              });

  s_songs_window = window_create();
  window_set_window_handlers(s_songs_window, (WindowHandlers){
                                                 .load = songs_window_load,
                                                 .unload = songs_window_unload,
                                             });

  s_nowplaying_window = window_create();
  window_set_window_handlers(s_nowplaying_window, (WindowHandlers){
                                                      .load = nowplaying_window_load,
                                                      .unload = nowplaying_window_unload,
                                                  });

  app_message_register_inbox_received(inbox_received_callback);
  app_message_register_inbox_dropped(inbox_dropped_callback);
  app_message_register_outbox_failed(outbox_failed_callback);
  app_message_open(4096, 4096);

  window_stack_push(s_main_window, true);
}

static void deinit(void)
{
  window_destroy(s_main_window);
  window_destroy(s_browse_window);
  window_destroy(s_songs_window);
  window_destroy(s_nowplaying_window);
}

int main(void)
{
  init();
  app_event_loop();
  deinit();
}
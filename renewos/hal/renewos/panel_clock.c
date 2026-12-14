/* SPDX-License-Identifier: GPL-3.0-only */
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "rv_panel.h"
#include "ui_locale.h"

struct DateTime {
    uint8_t second, minute, hour, day, month;
    uint16_t year;
    uint8_t weekday;
};
_Static_assert(sizeof(struct DateTime) == DateTime_bytes &&
               offsetof(struct DateTime, year) == DateTime_year, "OSOS RTC fields");

enum { DATE, TIME, ZONE, FORMAT, TITLE, ROOT_COUNT };
enum page { ROOT, EDIT_DATE, EDIT_TIME, REGIONS, CITIES };
static const char *const regions[] = {
    [TimeZoneRegion_Africa - 1] = "Africa",
    [TimeZoneRegion_Asia - 1] = "Asia",
    [TimeZoneRegion_Australia - 1] = "Australia",
    [TimeZoneRegion_Atlantic - 1] = "Atlantic",
    [TimeZoneRegion_Europe - 1] = "Europe",
    [TimeZoneRegion_NorthAmerica - 1] = "North America",
    [TimeZoneRegion_Pacific - 1] = "Pacific",
    [TimeZoneRegion_SouthAmerica - 1] = "South America"
};

static enum page page;
static struct DateTime draft;
static int hour24, in_title, region_row;
static const uint8_t *current_zone;
static uint8_t cities[TimeZone_Count]; /* ROM indexes, not native map indexes */
static char value[24];

/* DateTimeModel's two getters at 081f9ab0 and 081f9ae4. Its toggle
 * actions (0821dc24, 0821dc4c) also notify Str 8e8a and 8e8b. */
static RV_ARM void clock_options(void)
{
    void *prefs = PreferencesService_Get();
    typedef uint32_t (*get_fn)(void *, uint32_t, uint32_t);
    get_fn get = RV_METHOD(prefs, Preferences_get_method, get_fn);
    hour24 = get(prefs, 0x60a8, Service_Preferences) == Preference_TimeFormat24;
    in_title = get(prefs, 0x60ac, Service_Preferences) != 0x602f;
}

static RV_ARM void *clock_model(void)
{
    return ((void *(*)(void))0x081fa208)();
}

static RV_ARM void toggle(int row)
{
    typedef void (*toggle_fn)(void *);
    toggle_fn action = row == FORMAT ? (toggle_fn)0x081fa0f8 : (toggle_fn)0x081fa144;
    action(clock_model());
    clock_options();
}

/* Both native confirmations (0818eec0, 08190990) recalculate alarms.
 * A manual RTC write also forces the selection model to read the clock. */
static RV_ARM void clock_changed(int manual)
{
    typedef void (*update_fn)(void *);
    if (manual) {
        void *model = UI_GetSelectionModel();
        RV_METHOD(model, 0x1d4, update_fn)(model);
    }
    void *alarms = AlarmsService_Get();
    ((update_fn)0x080fde94)(alarms);
    ((int (*)(void *))0x080ff2cc)(alarms);
}

static RV_ARM void save_fields(void)
{
    /* 081f9f4c writes all six fields. Merge into a fresh reading so the
     * untouched date/time (including seconds) keeps advancing while editing. */
    struct DateTime now;
    RTC_ReadDateTime(&now);
    if (page == EDIT_DATE) {
        now.year = draft.year;
        now.month = draft.month;
        now.day = draft.day;
    } else {
        now.hour = draft.hour;
        now.minute = draft.minute;
    }
    ((int (*)(const struct DateTime *, unsigned))0x0808d7bc)(&now, 0x3f);
    clock_changed(1);
}

static const uint8_t *zone_at(int index)
{
    return TimeZones + index * TimeZone_bytes;
}

static const char *city_name(const uint8_t *zone)
{
    /* OSOS city IDs are contiguous even though the time-zone table is in
     * geographic order. Keep the selected zone ID independent of its text. */
    static const char *const armenian[] = {
        /* 03b4 */ "Ասունսիոն", "Բոգոտա", "Բրազիլիա", "Բուենոս Այրես",
        /* 03b8 */ "Կարակաս", "Կայեն", "Ջորջթաուն", "Գվատեմալա",
        /* 03bc */ "Հավանա", "Լա Պաս", "Լիմա", "Մանագուա",
        /* 03c0 */ "Մեխիկո", "Մոնտեվիդեո", "Պանամա", "Պարամարիբո",
        /* 03c4 */ "Պորտ օ Պրենս", "Կիտո", "Ռեսիֆի", "Ռիո դե Ժանեյրո",
        /* 03c8 */ "Սան Խոսե", "Սան Խուան", "Սան Սալվադոր", "Սանտյագո",
        /* 03cc */ "Սանտո Դոմինգո", "Սան Պաուլո", "Տեգուսիգալպա", "Գուամ",
        /* 03d0 */ "Հոնոլուլու", "Նումեա", "Պագո Պագո", "Վելինգտոն",
        /* 03d4 */ "Գրիտվիկեն", "Պոնտա Դելգադա", "Ռեյկյավիկ", "Ամստերդամ",
        /* 03d8 */ "Աթենք", "Բելգրադ", "Բեռլին", "Բրյուսել",
        /* 03dc */ "Բուխարեստ", "Բուդապեշտ", "Քարդիֆ", "Կոպենհագեն",
        /* 03e0 */ "Կորկ", "Դուբլին", "Էդինբուրգ", "Ժնև",
        /* 03e4 */ "Հելսինկի", "Ստամբուլ", "Կիև", "Լիսաբոն",
        /* 03e8 */ "Լյուբլյանա", "Լոնդոն", "Մադրիդ", "Մոսկվա",
        /* 03ec */ "Մյունխեն", "Օսլո", "Փարիզ", "Պրահա",
        /* 03f0 */ "Հռոմ", "Սոֆիա", "Սանկտ Պետերբուրգ", "Ստոկհոլմ",
        /* 03f4 */ "Վիեննա", "Վոլգոգրադ", "Վարշավա", "Զագրեբ",
        /* 03f8 */ "Ցյուրիխ", "Աքրա", "Ադիս Աբեբա", "Ալժիր",
        /* 03fc */ "Ասմարա", "Բամակո", "Բանգի", "Կահիրե",
        /* 0400 */ "Քեյփթաուն", "Կոնակրի", "Դակար", "Դար էս Սալամ",
        /* 0404 */ "Ջիբութի", "Դուալա", "Ֆրիթաուն", "Հարարե",
        /* 0408 */ "Կամպալա", "Խարտում", "Կինշասա", "Լագոս",
        /* 040c */ "Լուանդա", "Լուսակա", "Մապուտու", "Մոգադիշո",
        /* 0410 */ "Մոնրովիա", "Նայրոբի", "Նջամենա", "Նուակշոտ",
        /* 0414 */ "Ուագադուգու", "Ռաբաթ", "Տրիպոլի", "Թունիս",
        /* 0418 */ "Ադակ", "Անքորիջ", "Ատլանտա", "Օսթին",
        /* 041c */ "Բոստոն", "Կալգարի", "Կալիֆոռնիա", "Չիկագո",
        /* 0420 */ "Կոլումբուս", "Կուպերտինո", "Դալաս", "Դե Մոյն",
        /* 0424 */ "Դենվեր", "Դետրոյթ", "Հալիֆաքս", "Ինդիանապոլիս",
        /* 0428 */ "Նոքսվիլ", "Լոս Անջելես", "Մանչեսթեր", "Մեմֆիս",
        /* 042c */ "Մայամի", "Մինեապոլիս", "Մոնրեալ", "Նյու Յորք",
        /* 0430 */ "Նուուկ", "Օտտավա", "Ֆիլադելֆիա", "Ֆինիքս",
        /* 0434 */ "Պորտլենդ", "Ռեջայնա", "Սոլթ Լեյք Սիթի", "Սան Դիեգո",
        /* 0438 */ "Սան Ֆրանցիսկո", "Սիեթլ", "Սենթ Ջոնս", "Սենթ Լուիս",
        /* 043c */ "Տորոնտո", "Վանկուվեր", "Վաշինգտոն", "Վինիպեգ",
        /* 0440 */ "Աբու Դաբի", "Ամման", "Անադիր", "Անկարա",
        /* 0444 */ "Անտանանարիվու", "Բաղդադ", "Բանգկոկ", "Պեկին",
        /* 0448 */ "Բեյրութ", "Գուանչժոու", "Չեննայ", "Կոլոմբո",
        /* 044c */ "Դաքա", "Դամասկոս", "Դոհա", "Հանոյ",
        /* 0450 */ "Հոնկոնգ", "Իսլամաբադ", "Ջակարտա", "Երուսաղեմ",
        /* 0454 */ "Քաբուլ", "Կատմանդու", "Կալկաթա", "Կրասնոյարսկ",
        /* 0458 */ "Կուալա Լումպուր", "Քուվեյթ", "Մագադան", "Մալե",
        /* 045c */ "Մանամա", "Մանիլա", "Մեքքա", "Մումբայ",
        /* 0460 */ "Մասկատ", "Նյու Դելի", "Նովոսիբիրսկ", "Օմսկ",
        /* 0464 */ "Օսակա", "Պնոմ Պեն", "Պորտ Լուի", "Փհենյան",
        /* 0468 */ "Յանգոն", "Էր Ռիադ", "Սանաա", "Սեուլ",
        /* 046c */ "Շանհայ", "Սինգապուր", "Թայբեյ", "Տաշքենդ",
        /* 0470 */ "Թեհրան", "Հոշիմին", "Տյանցզին", "Տոկիո",
        /* 0474 */ "Ուլան Բատոր", "Վիկտորիա", "Վլադիվոստոկ", "Յակուտսկ",
        /* 0478 */ "Եկատերինբուրգ", "Ադելաիդա", "Բրիսբեն", "Կանբերա",
        /* 047c */ "Դարվին", "Հոբարտ", "Մելբուռն", "Պերթ",
        /* 0480 */ "Սիդնեյ",
    };
    static const char *const vietnamese[] = {
        /* 03b4 */ "Asunción", "Bogotá", "Brasília", "Buenos Aires",
        /* 03b8 */ "Caracas", "Cayenne", "Georgetown", "Guatemala",
        /* 03bc */ "Havana", "La Paz", "Lima", "Managua",
        /* 03c0 */ "Thành phố Mexico", "Montevideo", "Panama", "Paramaribo",
        /* 03c4 */ "Port-au-Prince", "Quito", "Recife", "Rio de Janeiro",
        /* 03c8 */ "San José", "San Juan", "San Salvador", "Santiago",
        /* 03cc */ "Santo Domingo", "São Paulo", "Tegucigalpa", "Guam",
        /* 03d0 */ "Honolulu", "Nouméa", "Pago Pago", "Wellington",
        /* 03d4 */ "Grytviken", "Ponta Delgada", "Reykjavík", "Amsterdam",
        /* 03d8 */ "Athens", "Belgrade", "Berlin", "Brussels",
        /* 03dc */ "Bucharest", "Budapest", "Cardiff", "Copenhagen",
        /* 03e0 */ "Cork", "Dublin", "Edinburgh", "Genève",
        /* 03e4 */ "Helsinki", "Istanbul", "Kyiv", "Lisbon",
        /* 03e8 */ "Ljubljana", "Luân Đôn", "Madrid", "Moskva",
        /* 03ec */ "Munich", "Oslo", "Paris", "Praha",
        /* 03f0 */ "Roma", "Sofia", "Saint Petersburg", "Stockholm",
        /* 03f4 */ "Viên", "Volgograd", "Warsaw", "Zagreb",
        /* 03f8 */ "Zürich", "Accra", "Addis Ababa", "Algiers",
        /* 03fc */ "Asmara", "Bamako", "Bangui", "Cairo",
        /* 0400 */ "Cape Town", "Conakry", "Dakar", "Dar es Salaam",
        /* 0404 */ "Djibouti", "Douala", "Freetown", "Harare",
        /* 0408 */ "Kampala", "Khartoum", "Kinshasa", "Lagos",
        /* 040c */ "Luanda", "Lusaka", "Maputo", "Mogadishu",
        /* 0410 */ "Monrovia", "Nairobi", "N'Djamena", "Nouakchott",
        /* 0414 */ "Ouagadougou", "Rabat", "Tripoli", "Tunis",
        /* 0418 */ "Adak", "Anchorage", "Atlanta", "Austin",
        /* 041c */ "Boston", "Calgary", "California", "Chicago",
        /* 0420 */ "Columbus", "Cupertino", "Dallas", "Des Moines",
        /* 0424 */ "Denver", "Detroit", "Halifax", "Indianapolis",
        /* 0428 */ "Knoxville", "Los Angeles", "Manchester", "Memphis",
        /* 042c */ "Miami", "Minneapolis", "Montréal", "New York",
        /* 0430 */ "Nuuk", "Ottawa", "Philadelphia", "Phoenix",
        /* 0434 */ "Portland", "Regina", "Salt Lake City", "San Diego",
        /* 0438 */ "San Francisco", "Seattle", "St. John's", "St. Louis",
        /* 043c */ "Toronto", "Vancouver", "Washington", "Winnipeg",
        /* 0440 */ "Abu Dhabi", "Amman", "Anadyr", "Ankara",
        /* 0444 */ "Antananarivo", "Baghdad", "Bangkok", "Bắc Kinh",
        /* 0448 */ "Beirut", "Quảng Châu", "Chennai", "Colombo",
        /* 044c */ "Dhaka", "Damascus", "Doha", "Hà Nội",
        /* 0450 */ "Hồng Kông", "Islamabad", "Jakarta", "Jerusalem",
        /* 0454 */ "Kabul", "Kathmandu", "Kolkata", "Krasnoyarsk",
        /* 0458 */ "Kuala Lumpur", "Kuwait", "Magadan", "Malé",
        /* 045c */ "Manama", "Manila", "Mecca", "Mumbai",
        /* 0460 */ "Muscat", "New Delhi", "Novosibirsk", "Omsk",
        /* 0464 */ "Osaka", "Phnom Penh", "Port Louis", "Bình Nhưỡng",
        /* 0468 */ "Yangon", "Riyadh", "Sana'a", "Seoul",
        /* 046c */ "Thượng Hải", "Singapore", "Đài Bắc", "Tashkent",
        /* 0470 */ "Tehran", "Thành phố Hồ Chí Minh", "Thiên Tân", "Tokyo",
        /* 0474 */ "Ulaanbaatar", "Victoria", "Vladivostok", "Yakutsk",
        /* 0478 */ "Yekaterinburg", "Adelaide", "Brisbane", "Canberra",
        /* 047c */ "Darwin", "Hobart", "Melbourne", "Perth",
        /* 0480 */ "Sydney",
    };
    _Static_assert(sizeof armenian / sizeof *armenian == TimeZone_Count, "Armenian city names");
    _Static_assert(sizeof vietnamese / sizeof *vietnamese == TimeZone_Count, "Vietnamese city names");
    uint32_t id = RV_FIELD(zone, TimeZone_city_name, uint32_t);
    switch (ui_locale_custom()) {
    case UI_ARMENIAN: return armenian[id - 0x0dad03b4];
    case UI_VIETNAMESE: return vietnamese[id - 0x0dad03b4];
    default: return ResourceService_GetString(UI_GetResourceService(), id);
    }
}

static const uint8_t *local_zone(void)
{
    /* Same browser preference as 0804a144. Do not initialize or select
     * anything in the native map just to display the current city. */
    void *browser = RV_FIELD(App, App_browser, void *);
    void *file = RV_FIELD(browser, MediaBrowser_preferences, void *);
    uint32_t id = RV_FIELD(file, PreferencesFile_time_zone_id, uint32_t);
    for (int i = 0; i < TimeZone_Count; ++i) {
        const uint8_t *zone = zone_at(i);
        if (RV_FIELD(zone, TimeZone_zone_id, uint16_t) == id || RV_FIELD(zone, 0, uint32_t) == id)
            return zone;
    }
    return NULL;
}

static RV_ARM int save_zone(const uint8_t *zone)
{
    /* 08190a40 creates the longitude-sorted map; 081f9ec8 takes a map
     * index, not a city ID. It applies the preference, DST and RTC offset
     * through 08165048, then notifies all three zone properties. */
    typedef const uint8_t *(*lookup_fn)(unsigned);
    lookup_fn lookup = (lookup_fn)0x080f4cc8;
    int borrowed = lookup(0) != NULL;
    if (!borrowed) {
        ((void (*)(void))0x080f4f10)();
        if (!lookup(0)) return 0;
    }
    unsigned index = ((unsigned (*)(unsigned))0x080f4d44)(RV_FIELD(zone, TimeZone_zone_id, uint16_t));
    if (index < TimeZone_Count) {
        ((void (*)(void *, unsigned))0x081f9ec8)(clock_model(), index);
        clock_changed(0);
    }
    if (!borrowed) ((void (*)(void))0x080f5048)(); /* 08190ae0 */
    return index < TimeZone_Count;
}

static void show(struct rv_panel *p, enum page next, int count, int selected)
{
    page = next;
    p->count = count;
    p->selected = selected;
    p->flags = next == EDIT_DATE || next == EDIT_TIME ? RV_PANEL_ADJUST : 0;
}

static void show_regions(struct rv_panel *p, int row)
{
    show(p, REGIONS, sizeof regions / sizeof regions[0], row);
}

static void show_cities(struct rv_panel *p, int row)
{
    region_row = row;
    int count = 0, selected = 0;
    for (int i = 0; i < TimeZone_Count; ++i) {
        const uint8_t *zone = zone_at(i);
        if (RV_FIELD(zone, TimeZone_region, uint16_t) != row + 1) continue;
        if (zone == current_zone) selected = count;
        cities[count++] = i;
    }
    show(p, CITIES, count, selected);
}

static const char *offset_string(int minutes)
{
    int magnitude = minutes < 0 ? -minutes : minutes;
    rv_format(value, sizeof value, "UTC%c%02d:%02d", minutes < 0 ? '-' : '+',
              magnitude / 60, magnitude % 60);
    return value;
}

static int display_hour(int hour)
{
    return hour24 ? hour : (hour + 11) % 12 + 1;
}

static void root_row(struct rv_panel *p, int row)
{
    static const char *const labels[] = {"Date", "Time", "Time Zone", "24-Hour Clock", "Time in Title"};
    p->label = ui_tr(labels[row]);
    if (row == DATE || row == TIME) {
        struct DateTime now;
        RTC_ReadDateTime(&now);
        if (row == DATE)
            rv_format(value, sizeof value, "%04d-%02d-%02d", now.year, now.month, now.day);
        else
            rv_format(value, sizeof value, hour24 ? "%02d:%02d%s" : "%d:%02d %s",
                      display_hour(now.hour), now.minute, hour24 ? "" : ui_tr(now.hour < 12 ? "AM" : "PM"));
        p->value = value;
    } else if (row == ZONE) {
        if (current_zone) {
            p->value = city_name(current_zone);
        } else {
            int16_t minutes;
            RTC_GetZoneOffsets(&minutes, NULL);
            p->value = offset_string(minutes);
        }
    } else {
        p->value = ui_tr((row == FORMAT ? hour24 : in_title) ? "On" : "Off");
    }
}

static void draw_row(struct rv_panel *p, int row)
{
    static const char *const date_labels[] = {"Year", "Month", "Day"};
    static const char *const time_labels[] = {"Hour", "Minute"};
    switch (page) {
    case ROOT: root_row(p, row); break;
    case REGIONS: p->label = ui_tr(regions[row]); break;
    case CITIES: {
        const uint8_t *zone = zone_at(cities[row]);
        p->label = city_name(zone);
        p->value = offset_string(TimeZone_GetOffsetMinutes(RV_FIELD(zone, TimeZone_zone_id, uint16_t)));
        break;
    }
    case EDIT_DATE:
        p->label = ui_tr(date_labels[row]);
        rv_format(value, sizeof value, "%02d", row == 0 ? draft.year : row == 1 ? draft.month : draft.day);
        p->value = value;
        break;
    case EDIT_TIME:
        if (row == 2) {
            rv_format(value, sizeof value, "%s/%s", ui_tr("AM"), ui_tr("PM"));
            p->label = value;
            p->value = ui_tr(draft.hour < 12 ? "AM" : "PM");
        } else {
            p->label = ui_tr(time_labels[row]);
            rv_format(value, sizeof value, "%02d", row == 0 ? display_hour(draft.hour) : draft.minute);
            p->value = value;
        }
        break;
    }
}

static void adjust(int field, int steps)
{
    /* Native picker 081deea8: bounded date, time wraps within the day.
     * Clamp the day on year changes as well as month changes. */
    if (page == EDIT_DATE) {
        static const uint8_t days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
        if (field == 0) draft.year = rv_clamp(draft.year + steps, 2001, 2099);
        if (field == 1) draft.month = rv_clamp(draft.month + steps, 1, 12);
        int last = days[draft.month - 1] + (draft.month == 2 && draft.year % 4 == 0);
        draft.day = rv_clamp(draft.day + (field == 2 ? steps : 0), 1, last);
    } else if (page == EDIT_TIME) {
        int unit = field == 0 ? 60 : field == 1 ? 1 : 720;
        int minutes = draft.hour * 60 + draft.minute + (steps % 1440) * unit;
        minutes = (minutes % 1440 + 1440) % 1440;
        draft.hour = minutes / 60;
        draft.minute = minutes % 60;
    }
}

int panel_clock(struct rv_panel *p, int event, int arg)
{
    switch (event) {
    case RV_PANEL_OPEN:
        clock_options();
        current_zone = local_zone();
        show(p, ROOT, ROOT_COUNT, DATE);
        break;
    case RV_PANEL_ROW: draw_row(p, arg); break;
    case RV_PANEL_WHEEL: adjust(p->selected, arg); break;
    case RV_PANEL_BACK:
        if (page == ROOT) return RV_PANEL_CLOSE;
        if (page == CITIES) show_regions(p, region_row);
        else show(p, ROOT, ROOT_COUNT, page == REGIONS ? ZONE : page == EDIT_TIME ? TIME : DATE);
        break;
    case RV_PANEL_SELECT:
        if (page == ROOT) {
            if (arg == DATE || arg == TIME) {
                RTC_ReadDateTime(&draft);
                show(p, arg == DATE ? EDIT_DATE : EDIT_TIME, arg == TIME && hour24 ? 2 : 3, 0);
            } else if (arg == ZONE) {
                show_regions(p, current_zone ? RV_FIELD(current_zone, TimeZone_region, uint16_t) - 1 : 0);
            } else {
                toggle(arg);
            }
        } else if (page == REGIONS) {
            show_cities(p, arg);
        } else if (page == CITIES) {
            const uint8_t *zone = zone_at(cities[arg]);
            if (!save_zone(zone)) return RV_PANEL_UNAVAILABLE;
            current_zone = zone;
            show(p, ROOT, ROOT_COUNT, ZONE);
        } else if (arg + 1 < p->count) {
            p->selected = arg + 1;
        } else {
            save_fields();
            show(p, ROOT, ROOT_COUNT, page == EDIT_TIME ? TIME : DATE);
        }
        break;
    }
    return RV_PANEL_OK;
}

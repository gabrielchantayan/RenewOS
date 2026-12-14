import "./AquaTools.css";
import React from "react";
import { t } from "../lib/i18n.ts";
import {
  colorLabel,
  colorName,
  cropArtwork,
  darkAccents,
  landscapes,
  lightAccents,
  originals,
  presetChoice,
  type ThemeChoice,
  themeError,
  themeName,
  withArtwork,
} from "../lib/themes";
import { ThemePreview } from "./ThemePreview";
import { Button } from "./ui/Button";

interface ThemePickerProps {
  choice?: ThemeChoice;
  onChange: (choice?: ThemeChoice) => void;
  disabled: boolean;
  showGallery?: boolean;
}

const field = "flex min-h-8 items-center justify-between gap-2";
const input = "theme-input w-3/5";

function Pair({
  label,
  hideLabel,
  values,
  second,
  onChange,
}: {
  label: string;
  hideLabel?: boolean;
  values: [string, string];
  second: boolean;
  onChange: (second: boolean) => void;
}) {
  return (
    <div className={field}>
      {!hideLabel && <span>{label}:</span>}
      <fieldset aria-label={label} className="theme-segments">
        {values.map((value, i) => (
          <button
            key={value}
            type="button"
            aria-pressed={second === (i === 1)}
            onClick={() => onChange(i === 1)}
          >
            {value}
          </button>
        ))}
      </fieldset>
    </div>
  );
}

function Picture({ choice, small }: { choice: ThemeChoice; small?: boolean }) {
  const image = choice.artwork?.preview ?? choice.preset.image;
  const { menuLight, dark, light, night, day } = choice.options;
  const bg = menuLight ? light : dark;
  const accent = menuLight ? day : night;
  return (
    <span
      className={`theme-picture ${small ? "h-9 w-12 shrink-0" : "aspect-[1.6]"}`}
      style={{
        backgroundImage: image
          ? `url("${image}")`
          : `repeating-radial-gradient(ellipse at 115% 140%, transparent 0 9%, ${accent}26 9.5% 17%), linear-gradient(135deg, ${bg}, color-mix(in srgb, ${bg}, ${accent} 55%))`,
      }}
    />
  );
}

function summary({ playerLight, menuLight }: ThemeChoice["options"]) {
  return `${playerLight ? t("Light player") : t("Dark player")} · ${menuLight ? t("Light menus") : t("Dark menus")}`;
}

export function ThemePicker({ choice, onChange, disabled, showGallery }: ThemePickerProps) {
  const [preview, setPreview] = React.useState<ThemeChoice>();
  return (
    <div className="tool-well mt-3 text-left">
      <div className="flex flex-wrap items-center gap-2 px-3 py-2">
        {choice && <Picture choice={choice} small />}
        <div className="min-w-0 flex-1" role="status">
          <p className="truncate font-bold">{choice ? themeName(choice) : t("Theme")}</p>
          <p className="text-xs text-muted">
            {choice ? summary(choice.options) : t("Keep current theme")}
          </p>
        </div>
        {choice && (
          <Button.Root size="compact" disabled={disabled} onClick={() => onChange()}>
            <Button.Label>{t("Keep current theme")}</Button.Label>
          </Button.Root>
        )}
        <Button.Root
          size="compact"
          disabled={disabled}
          aria-haspopup="dialog"
          onClick={() => setPreview(choice ?? galleries[0].items[0])}
        >
          <Button.Label>{choice ? t("Change theme…") : t("Choose theme…")}</Button.Label>
        </Button.Root>
      </div>
      {showGallery && (
        <div className="theme-browser">
          <Gallery
            choice={choice}
            selected={choice}
            onSelect={setPreview}
            disabled={disabled}
            opensDialog
          />
        </div>
      )}
      {preview && (
        <ThemeStudio
          initial={preview}
          selected={choice}
          onUse={onChange}
          onClose={() => setPreview(undefined)}
        />
      )}
    </div>
  );
}

const galleries = [
  { title: t("Landscapes"), items: landscapes.map(presetChoice) },
  { title: t("RenewOS originals"), items: originals.map(presetChoice) },
];

function Gallery({
  choice,
  selected,
  onSelect,
  disabled,
  opensDialog,
}: {
  choice?: ThemeChoice;
  selected?: ThemeChoice;
  onSelect: (item: ThemeChoice) => void;
  disabled?: boolean;
  opensDialog?: boolean;
}) {
  function thumbnail(item: ThemeChoice) {
    const custom = !!item.options.name;
    const active = choice?.preset === item.preset && custom === !!choice.options.name;
    const shown = active ? choice : item;
    const name = themeName(shown);
    return (
      <button
        key={item.preset.id}
        type="button"
        aria-pressed={active}
        aria-haspopup={opensDialog ? "dialog" : undefined}
        disabled={disabled}
        title={name}
        className="theme-thumbnail"
        onClick={() => onSelect(opensDialog ? shown : item)}
      >
        <span className="relative block">
          <Picture choice={shown} />
          <span
            className="absolute right-1 bottom-1 flex border border-white shadow-sm"
            aria-hidden="true"
          >
            {(["dark", "night", "day"] as const).map((key) => (
              <span key={key} className="size-2" style={{ background: shown.options[key] }} />
            ))}
          </span>
        </span>
        <span className="mt-0.5 block truncate">{name}</span>
      </button>
    );
  }
  return (
    <>
      {galleries.map(({ title, items }) => (
        <section key={title}>
          <h3 className="tool-list-header">{title}</h3>
          <div className="theme-grid">{items.map(thumbnail)}</div>
        </section>
      ))}
      {selected?.options.name && (
        <section>
          <h3 className="tool-list-header">{t("Your theme")}</h3>
          <div className="theme-grid">{thumbnail(selected)}</div>
        </section>
      )}
    </>
  );
}

function ColorField({
  label,
  value,
  onChange,
}: {
  label: string;
  value: string;
  onChange: (color: string) => void;
}) {
  return (
    <label className={field}>
      {label}:
      <span className="theme-color-field relative flex items-center gap-2">
        {colorLabel(colorName(value))}
        <span className="theme-swatch h-5 w-10" style={{ background: value }} />
        <input
          type="color"
          aria-label={label}
          className="absolute inset-0 size-full cursor-pointer opacity-0"
          value={value}
          onChange={(event) => onChange(event.target.value)}
        />
      </span>
    </label>
  );
}

function ThemeStudio({
  initial,
  selected,
  onUse,
  onClose,
}: {
  initial: ThemeChoice;
  selected?: ThemeChoice;
  onUse: (result: ThemeChoice) => void;
  onClose: () => void;
}) {
  const dialog = React.useRef<HTMLDialogElement>(null);
  const [choice, setChoice] = React.useState(initial);
  const [beforeEdit, setBeforeEdit] = React.useState<ThemeChoice>();
  const [picked, setPicked] = React.useState<{ day?: string; night?: string }>({});
  const [menus, setMenus] = React.useState(false);
  const [uploading, setUploading] = React.useState(false);
  const [imageError, setImageError] = React.useState("");
  React.useLayoutEffect(() => {
    dialog.current?.showModal();
  }, []);

  const creating = !!beforeEdit;
  const { preset, artwork, options } = choice;
  const scenery = !!(artwork || preset.image);
  const light = menus ? options.menuLight : options.playerLight;
  const accent = light ? options.day : options.night;
  const key = light ? "day" : "night";
  const original = beforeEdit?.preset === preset ? beforeEdit.options[key] : preset[key];
  const originalLabel = colorLabel(colorName(original));
  const custom = picked[key];
  const quick = light ? lightAccents : darkAccents;
  const error = creating && themeError(options);
  const name = options.name.trim();
  const change = (patch: Partial<typeof options>) => {
    setChoice((current) => ({ ...current, options: { ...current.options, ...patch } }));
  };
  const setAccent = (color: string) => {
    const label = colorName(color);
    change(light ? { day: color, dayName: label } : { night: color, nightName: label });
  };
  const chooseImage = async (file: File) => {
    setUploading(true);
    setImageError("");
    try {
      const image = await cropArtwork(file);
      setChoice((current) => withArtwork(current, image));
      setMenus(false);
    } catch {
      setImageError(t("Could not open this image. Try a JPEG, PNG or WebP."));
    } finally {
      setUploading(false);
    }
  };
  const cancel = () => {
    if (beforeEdit) {
      setChoice(beforeEdit);
      setBeforeEdit(undefined);
      setPicked({});
      setImageError("");
    } else {
      dialog.current?.close();
    }
  };

  return (
    <dialog ref={dialog} className="theme-studio" aria-labelledby="theme-title" onClose={onClose}>
      <h2 id="theme-title" className="theme-titlebar">
        {creating
          ? beforeEdit.options.name
            ? t("Edit theme")
            : t("Create theme")
          : t("Choose your theme")}
      </h2>
      <div className="theme-workspace">
        <div className="theme-preview-pane">
          <Pair
            label={t("Preview")}
            hideLabel
            values={[t("Now Playing"), t("Menus")]}
            second={menus}
            onChange={setMenus}
          />
          <ThemePreview choice={choice} menus={menus} />
          <div className="w-full max-w-60">
            {scenery ? (
              <>
                <Pair
                  label={t("Player mode")}
                  values={[t("Light"), t("Dark")]}
                  second={!options.playerLight}
                  onChange={(dark) => {
                    change({ playerLight: !dark });
                    setMenus(false);
                  }}
                />
                <Pair
                  label={t("Menu mode")}
                  values={[t("Light"), t("Dark")]}
                  second={!options.menuLight}
                  onChange={(dark) => {
                    change({ menuLight: !dark });
                    setMenus(true);
                  }}
                />
              </>
            ) : (
              <Pair
                label={t("Mode")}
                values={[t("Light"), t("Dark")]}
                second={!light}
                onChange={(dark) => change({ playerLight: !dark, menuLight: !dark })}
              />
            )}
          </div>
        </div>
        <div
          key={creating ? "editor" : "gallery"}
          className={creating ? "theme-editor" : "theme-browser"}
        >
          {!creating ? (
            <Gallery
              choice={choice}
              selected={selected}
              onSelect={(item) => {
                setChoice(item);
                setMenus(false);
              }}
            />
          ) : (
            <>
              <label className={field}>
                {t("Name:")}
                <input
                  className={input}
                  value={options.name}
                  placeholder={t("My theme")}
                  maxLength={31}
                  onChange={(event) => change({ name: event.target.value })}
                />
              </label>
              <label className={field}>
                {t("Start with:")}
                <select
                  className={input}
                  value={preset.id}
                  disabled={uploading}
                  onChange={(event) => {
                    const id = Number(event.target.value);
                    const base = (id < 9 ? originals : landscapes).find((item) => item.id === id);
                    if (!base) return;
                    const next = presetChoice(base);
                    next.options.name = options.name;
                    setPicked({});
                    setChoice(next);
                    setImageError("");
                    setMenus(false);
                  }}
                >
                  {galleries.map(({ title, items }) => (
                    <optgroup label={title} key={title}>
                      {items.map((item) => (
                        <option key={item.preset.id} value={item.preset.id}>
                          {themeName(item)}
                        </option>
                      ))}
                    </optgroup>
                  ))}
                </select>
              </label>
              <div className={field}>
                {t("Artwork:")}
                <div className="flex items-center gap-2">
                  {artwork && (
                    <Button.Root
                      size="compact"
                      disabled={uploading}
                      onClick={() => {
                        setChoice(withArtwork(choice));
                        setImageError("");
                        setMenus(false);
                      }}
                    >
                      <Button.Label>{t("Remove")}</Button.Label>
                    </Button.Root>
                  )}
                  <label className="aqua-button aqua-button-compact theme-upload">
                    {uploading
                      ? t("Preparing…")
                      : artwork
                        ? t("Replace image…")
                        : t("Choose image…")}
                    <input
                      type="file"
                      accept="image/png,image/jpeg,image/webp"
                      className="absolute inset-0 size-full cursor-pointer opacity-0"
                      disabled={uploading}
                      onChange={(event) => {
                        const file = event.target.files?.[0];
                        event.target.value = "";
                        if (file) void chooseImage(file);
                      }}
                    />
                  </label>
                </div>
              </div>
              <p className="text-right text-xs text-muted">
                {t("JPEG, PNG or WebP · Centered crop, 320 × 240")}
              </p>
              {imageError && (
                <p role="alert" className="mt-2 text-xs text-error">
                  {imageError}
                </p>
              )}
              <h3>{t("Colors")}</h3>
              <p className="my-1 text-xs text-muted">
                {t("Switch modes in the preview to edit each palette. Both are included.")}
              </p>
              <ColorField
                label={light ? t("Light background") : t("Dark background")}
                value={light ? options.light : options.dark}
                onChange={(color) => change(light ? { light: color } : { dark: color })}
              />
              <ColorField
                label={light ? t("Light accent") : t("Dark accent")}
                value={accent}
                onChange={(color) => {
                  setPicked((current) => ({ ...current, [key]: color }));
                  setAccent(color);
                }}
              />
              <div className={field}>
                {t("Theme accent:")}
                <Button.Root
                  size="compact"
                  aria-label={t("Theme accent {color}", { color: originalLabel })}
                  aria-pressed={accent === original}
                  onClick={() => setAccent(original)}
                >
                  <span
                    className="theme-swatch relative z-20 size-3.5"
                    style={{ background: original }}
                  />
                  <Button.Label>
                    {originalLabel}
                    {accent === original && <span aria-hidden="true"> ✓</span>}
                  </Button.Label>
                </Button.Root>
              </div>
              <div className={field}>
                {t("Quick colors:")}
                <div className="flex flex-wrap justify-end gap-1.5">
                  {Object.entries({ ...quick, ...(custom && { [custom]: colorName(custom) }) })
                    .filter(([color]) => color !== original)
                    .map(([color, name]) => {
                      const label = colorLabel(name);
                      return (
                        <button
                          key={color}
                          type="button"
                          className="theme-swatch size-5"
                          style={{ background: color }}
                          title={label}
                          aria-label={t("Accent {color}", { color: label })}
                          aria-pressed={color === accent}
                          onClick={() => setAccent(color)}
                        />
                      );
                    })}
                </div>
              </div>
              <h3>{t("Player & menus")}</h3>
              <Pair
                label={t("Layout")}
                values={[t("Poster"), t("Split")]}
                second={!options.poster}
                onChange={(split) => {
                  change({ poster: !split });
                  setMenus(false);
                }}
              />
              {scenery ? (
                <p className={field}>
                  {t("Backdrop:")} <span className="text-muted">{t("Scenery")}</span>
                </p>
              ) : (
                <Pair
                  label={t("Backdrop")}
                  values={[t("Solid"), t("Blur")]}
                  second={options.blur}
                  onChange={(blur) => {
                    change({ blur });
                    setMenus(false);
                  }}
                />
              )}
              <Pair
                label={t("Highlight")}
                values={[t("Fill"), t("Tint")]}
                second={!options.fill}
                onChange={(tint) => {
                  change({ fill: !tint });
                  setMenus(true);
                }}
              />
              <label className={field}>
                {t("Compact rows")}
                <input
                  type="checkbox"
                  className="size-3.5 accent-[#3875d7]"
                  checked={options.compact}
                  onChange={(event) => {
                    change({ compact: event.target.checked });
                    setMenus(true);
                  }}
                />
              </label>
            </>
          )}
        </div>
      </div>
      <footer className="theme-footer">
        {error && (
          <p role="alert" className="mb-3 text-xs text-error">
            {error}
          </p>
        )}
        <div className="flex flex-wrap items-center justify-end gap-2">
          <div className="mr-auto min-w-0 flex-1 text-xs text-muted" role="status">
            <p className="truncate font-bold text-ink">
              {creating ? name || t("Name your theme") : themeName(choice)}
            </p>
            <p>
              {options.poster ? t("Poster") : t("Split")} ·{" "}
              {scenery ? t("Scenery") : options.blur ? t("Blur") : t("Solid")}
            </p>
          </div>
          {!creating && (
            <Button.Root size="compact" onClick={() => setBeforeEdit(choice)}>
              <Button.Label>{options.name ? t("Edit theme") : t("Create theme…")}</Button.Label>
            </Button.Root>
          )}
          <Button.Root size="compact" disabled={uploading} onClick={cancel}>
            <Button.Label>{t("Cancel")}</Button.Label>
          </Button.Root>
          <Button.Root
            size="compact"
            intent="primary"
            disabled={uploading || !!error || (creating && !name)}
            onClick={() => {
              onUse({ ...choice, options: { ...options, name } });
              dialog.current?.close();
            }}
          >
            <Button.Label>{creating ? t("Save & use theme") : t("Use this theme")}</Button.Label>
          </Button.Root>
        </div>
      </footer>
    </dialog>
  );
}

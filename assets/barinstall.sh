#!/bin/sh
set -eu

usage() {
  echo "Usage: $0 [--no-wait] /path/to/file.bar" >&2
  echo "  --no-wait  submit the install request to PPS and exit without" >&2
  echo "             waiting for the result. Needed when the package being" >&2
  echo "             installed is the caller itself: the installer kills the" >&2
  echo "             running app, so there is nobody left to read the result." >&2
}

die() {
  echo "barinstall: $*" >&2
  exit 1
}

choose_qexec_ctx() {
  # Old firmwares used /q/__upd. Newer ones may not have /q, but still provide setuid wrappers under /bin/.
  #
  # The wrapper must accept a shell command on stdin and execute it with elevated permissions.
  # Prefer *upd/pps contexts since writing installer requests requires access to /pps/system/installer/...
  #
  # Рут-прошивка v4 (замер на аппарате 23.10.2026) выкинула почти весь зверинец
  # обёрток: из setuid остались только __root, __apps, __android_root,
  # __android_system и g_nto. Без __root скрипт скатывался на __apps, а он в
  # /pps/system/installer/upd/current (upd:upd, drwxrwsr-x) писать не может —
  # заявка не доходила, и установка молча не начиналась.
  #
  # __root — uid root + gid nto, то есть строго больше, чем давал __upd, так что
  # штатный путь через PPS на v4 остаётся в силе: менять механизм не нужно.
  # Порядок намеренный: там, где __upd ещё есть, ничего не меняется.
  for p in /q/__upd /bin/__upd /bin/__pps /bin/__android_install \
           /base/bin/__root /bin/__root /base/sbin/__root /q/__root /base/bin/u_root \
           /bin/__apps; do
    if [ -x "$p" ]; then
      echo "$p"
      return 0
    fi
  done
  echo ""
  return 0
}

# Рутовая обёртка или обёртка службы обновления? От этого зависит имя объекта
# заявки (см. ниже), поэтому вынесено отдельно.
ctx_is_root() {
  case "$1" in
    */__root|*/u_root) return 0 ;;
    *) return 1 ;;
  esac
}

NO_WAIT=0
case "${1-}" in
  --no-wait)
    NO_WAIT=1
    shift
    ;;
esac

BAR_PATH="${1-}"
if [ -z "$BAR_PATH" ]; then
  usage
  exit 2
fi

case "$BAR_PATH" in
  file://*) BAR_PATH="${BAR_PATH#file://}" ;;
esac

if [ ! -f "$BAR_PATH" ]; then
  die "BAR not found: $BAR_PATH"
fi

if ! sed -n '1p' /dev/null >/dev/null 2>&1; then
  die "Missing 'sed' (required to parse META-INF/MANIFEST.MF)"
fi

TMP_MF="/tmp/barinstall_manifest.$$"
TMP_REQ="/tmp/barinstall_req.$$"
cleanup() {
  rm -f "$TMP_MF" "$TMP_REQ" >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM
if ! unzip -p "$BAR_PATH" META-INF/MANIFEST.MF 2>/dev/null >"$TMP_MF"; then
  die "Failed to read META-INF/MANIFEST.MF via unzip from: $BAR_PATH"
fi

pkg_id="$(sed -n '/^Package-Id:/ { s/^Package-Id:[[:space:]]*//; s/\r$//; p; q; }' "$TMP_MF" 2>/dev/null || true)"
pkg_name="$(sed -n '/^Package-Name:/ { s/^Package-Name:[[:space:]]*//; s/\r$//; p; q; }' "$TMP_MF" 2>/dev/null || true)"
pkg_ver="$(sed -n '/^Package-Version-Id:/ { s/^Package-Version-Id:[[:space:]]*//; s/\r$//; p; q; }' "$TMP_MF" 2>/dev/null || true)"

if [ -z "$pkg_id" ]; then
  die "Can't parse Package-Id from META-INF/MANIFEST.MF"
fi

INSTALL_DIR="/var/android"
INSTALLER_PPS="/pps/system/installer/upd/current"
DEST_BAR="$INSTALL_DIR/$pkg_id.bar"

QEXEC_CTX="$(choose_qexec_ctx)"
if [ -n "$QEXEC_CTX" ]; then
  echo "qexec: $QEXEC_CTX"
else
  echo "qexec: (direct)"
fi

# Имя объекта заявки и наличие строки `@<имя>` зависят от того, какой обёрткой
# мы пишем.
#
# Через __upd/__pps годами работало `runtimeInstall.<pkgid>` со строкой `@<pkgid>`
# -- там не меняем ничего. Для рутовой обёртки берём имя и формат самой прошивки:
# `sud_install_package` (/base/scripts/sudtools.sh:433) пишет `job.<имя файла>` и
# БЕЗ строки `@<имя>`. На аппарате после прошивки лежит живой тому пример --
# `job.Term49.bar` с `progress::100` и `result::success`. Повторяем за прошивкой,
# потому что `runtimeInstall.*` на root v4 не проверен.
if ctx_is_root "$QEXEC_CTX"; then
  RUNTIME_OBJ="$INSTALLER_PPS/job.$pkg_id.bar"
  REQ_HEADER=""
else
  RUNTIME_OBJ="$INSTALLER_PPS/runtimeInstall.$pkg_id"
  REQ_HEADER="@$pkg_id"
fi

qexec() {
  ctx="$1"
  shift
  if [ -x "$ctx" ]; then
    # Execute command string via the impersonation wrapper (expects command on stdin).
    #
    # `exit` в конце — так зовёт обёртки сама рут-прошивка v4
    # (/var/rootdata/install.sh, функция run_as: heredoc и строка `exit`).
    # Лишним он не бывает: ksh читает stdin до конца файла.
    { echo "$*"; echo exit; } | "$ctx" >/dev/null 2>&1 || return $?
    return 0
  fi
  # Fallback: run directly (works only if current user has permissions).
  sh -c "$*" >/dev/null 2>&1
}

qcat() {
  ctx="$1"
  file="$2"
  if [ -x "$ctx" ]; then
    { echo "cat \"$file\" 2>/dev/null"; echo exit; } | "$ctx" 2>/dev/null || true
    return 0
  fi
  cat "$file" 2>/dev/null || true
}

echo "Package-Id: $pkg_id"
if [ -n "$pkg_name" ]; then
  echo "Package-Name: $pkg_name"
fi
if [ -n "$pkg_ver" ]; then
  echo "Package-Version-Id: $pkg_ver"
fi
echo "Source: $BAR_PATH"
echo "Dest:   $DEST_BAR"
echo

# Ensure install dir exists and is writable for installer (common requirement with unsigned installer module).
mkdir -p "$INSTALL_DIR" >/dev/null 2>&1 || true
chmod 777 "$INSTALL_DIR" >/dev/null 2>&1 || true
qexec "$QEXEC_CTX" "mkdir -p \"$INSTALL_DIR\"; chmod 777 \"$INSTALL_DIR\"" || true

# Copy the BAR to a path accessible by installer (keep it stable for overwrites).
rm -f "$DEST_BAR" >/dev/null 2>&1 || true
if ! cp -f "$BAR_PATH" "$DEST_BAR" >/dev/null 2>&1; then
  qexec "$QEXEC_CTX" "rm -f \"$DEST_BAR\"; cp -f \"$BAR_PATH\" \"$DEST_BAR\"" \
    || die "Failed to copy BAR into $INSTALL_DIR (need permissions or /q wrappers)"
fi
chmod 777 "$DEST_BAR" >/dev/null 2>&1 || qexec "$QEXEC_CTX" "chmod 777 \"$DEST_BAR\"" || true

# Create installer request in PPS (action::install + package_location).
{
  if [ -n "$REQ_HEADER" ]; then
    echo "$REQ_HEADER"
  fi
  echo "action::install"
  echo "package_location::$DEST_BAR"
  echo "extras::"
} >"$TMP_REQ"

# Короткий таймаут установщика убивает большие пакеты -- снимаем метку ДО заявки.
#
# sud.sh (/base/usr/sbin/sud.sh) смотрит на /dev/shmem/sud_handover: если метка
# есть, установщик поднимается с `--timeout 60`, если нет -- с `--timeout 300`, и
# тут же создаёт метку заново. То есть короткий режим -- это норма, а длинный
# достаётся только первому запуску после снятия метки. Для гигабайтного пакета это
# смертельно: установка Modern Combat 4 (1,1 ГБ) умирала на `progress::53` с
# `result::failure 500 KeyboardInterrupt`. Поэтому метку снимаем здесь, перед
# заявкой, а не только после успеха.
qexec "$QEXEC_CTX" "rm -f /dev/shmem/sud_handover" || rm -f /dev/shmem/sud_handover 2>/dev/null || true

qexec "$QEXEC_CTX" "rm -f \"$RUNTIME_OBJ\"" || true
qexec "$QEXEC_CTX" "cat \"$TMP_REQ\" > \"$RUNTIME_OBJ\"; chmod 777 \"$RUNTIME_OBJ\"" \
  || die "Failed to write installer request into PPS: $RUNTIME_OBJ"

echo "Installing..."

# Самообновление: запрос в PPS уже записан, дальше установку ведёт системная
# служба (ppsnetd -> sud.sh), и наша жизнь ей не нужна. Ждать результат здесь
# нельзя -- установщик убьёт приложение, которое нас запустило, вместе с нами.
if [ "$NO_WAIT" = "1" ]; then
  echo "Install request submitted; not waiting for result (--no-wait)"
  exit 0
fi

echo "Waiting for result in: $RUNTIME_OBJ"

# Ждём, пока установщик ДВИГАЕТСЯ, а не фиксированные три минуты.
#
# Плоский потолок 180 с врал на больших пакетах: установка гигабайтного BAR идёт
# дольше, скрипт уходил с «Timed out waiting for installer result», приложение
# показывало таймаут -- а установщик в это время работал, и настоящий итог
# (`result::failure 500 KeyboardInterrupt` на 53 %) читать было уже некому.
#
# Признак жизни -- строка `progress::` в объекте PPS: её пишет сам установщик.
# Сдаёмся, только если движения нет STALL_S подряд; общий предел MAX_S -- страховка
# на случай бесконечно ползущего progress. Оба порога можно поднять из среды, не
# пересобирая пакет.
STALL_S="${BARINSTALL_STALL_S:-180}"
MAX_S="${BARINSTALL_MAX_S:-3600}"

elapsed=0
stall=0
last_progress=""
while [ "$elapsed" -lt "$MAX_S" ]; do
  obj="$(qcat "$QEXEC_CTX" "$RUNTIME_OBJ" 2>/dev/null || true)"
  # echo, а не printf: в оболочке устройства printf нет вовсе
  # ("printf: cannot execute - No such file or directory"), и весь разбор молча
  # давал пустоту -- скрипт докладывал «нет движения», пока установщик работал.
  result_line="$(echo "$obj" | sed -n '/^result::/ { p; q; }' 2>/dev/null || true)"
  if [ -n "$result_line" ]; then
    echo "$result_line"
    case "$result_line" in
      *result::success*)
        # Запись в /pps/system/installer/upd/current/ поднимает ppsnetd -> sud.sh, и
        # тот вернул метку. Снимаем её снова: иначе следующий запуск установщика
        # будет с коротким таймаутом и будет перезапускаться каждую минуту (расход
        # батареи), а заодно большой пакет опять не встанет.
        qexec "$QEXEC_CTX" "rm -f /dev/shmem/sud_handover" || rm -f /dev/shmem/sud_handover 2>/dev/null || true
        # Промежуточная копия больше не нужна: установщик её прочитал. Раньше она
        # оставалась навсегда, и /var/android дорос до 2,3 ГБ из 45 копий (Modern
        # Combat 4 -- 1,1 ГБ, Modern Combat 3 -- 770 МБ). Удаляется только копия
        # этого пакета: рядом лежат копии чужих установок, и они не наши.
        # Оригинал никуда не девается -- он остаётся там, откуда его брали.
        qexec "$QEXEC_CTX" "rm -f \"$DEST_BAR\"" || rm -f "$DEST_BAR" 2>/dev/null || true
        if [ -f "$DEST_BAR" ]; then
          echo "note: staged copy left behind: $DEST_BAR"
        else
          echo "Cleaned: $DEST_BAR"
        fi
        echo "OK"
        exit 0
        ;;
      *result::failure*)
        # Копию удаляем и на отказе. Раньше она оставалась "для повтора", чтобы
        # не копировать гигабайт заново, -- но оригинал никуда не девается, а
        # вот брошенная копия забивает /var/android ровно так же, как на успехе
        # (там уже доросло до 2,3 ГБ, см. выше). Хуже того, при повторе
        # установщик читал бы те же байты: если отказ был из-за недокачанного
        # файла, повтор падал бы снова и снова по уже исправленной причине.
        qexec "$QEXEC_CTX" "rm -f \"$DEST_BAR\"" || rm -f "$DEST_BAR" 2>/dev/null || true
        if [ -f "$DEST_BAR" ]; then
          echo "note: staged copy left behind: $DEST_BAR"
        else
          echo "Cleaned: $DEST_BAR"
        fi
        die "FAILED"
        ;;
    esac
  fi

  progress_line="$(echo "$obj" | sed -n '/^progress::/ { p; q; }' 2>/dev/null || true)"
  if [ "$progress_line" != "$last_progress" ]; then
    last_progress="$progress_line"
    stall=0
    if [ -n "$progress_line" ]; then
      echo "$progress_line"
    fi
  else
    stall=$((stall + 1))
    if [ "$stall" -ge "$STALL_S" ]; then
      die "No progress for ${STALL_S}s (last: ${last_progress:-none})"
    fi
  fi

  sleep 1
  elapsed=$((elapsed + 1))
done

die "Gave up after ${MAX_S}s (last: ${last_progress:-none})"

# Shared by preflight and install. Respect explicit overrides, including errors.
resolve_php_cli() {
    local candidate
    local -a installed=()
    if [[ -n "${PHP_BIN:-}" ]]; then
        command -v "$PHP_BIN" || {
            echo "PHP_BIN 不可执行：$PHP_BIN。请修正，或执行 unset PHP_BIN 后自动检测。" >&2
            return 1
        }
        return 0
    fi
    for candidate in /www/server/php/[0-9]*/bin/php; do
        if [[ -x "$candidate" && -f "$candidate" ]]; then installed+=("$candidate"); fi
    done
    case ${#installed[@]} in
        0) command -v php || { echo "未找到 PHP CLI，请设置 PHP_BIN。" >&2; return 1; } ;;
        1) echo "${installed[0]}" ;;
        *) echo "检测到多个宝塔 PHP，请按站点版本设置 PHP_BIN：${installed[*]}" >&2; return 1 ;;
    esac
}

check_php_cli() {
    "$PHP_BIN" -r '
        echo "PHP ", PHP_VERSION, PHP_EOL;
        if (PHP_VERSION_ID < 80000 || !extension_loaded("pdo_sqlite")) {
            fwrite(STDERR, "需要 PHP 8.0+ 及 pdo_sqlite 扩展。".PHP_EOL);
            exit(1);
        }
        echo "pdo_sqlite OK", PHP_EOL;'
}

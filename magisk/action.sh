#!/system/bin/sh

DB1="/data/data/com.oplus.cosa/databases/db_game_database"
DB2="/data/user_de/0/com.oplus.cosa/databases/db_game_database"
SQLITE="/data/adb/modules/LittleYouran/tool/sqlite3"
MD="/storage/emulated/0/Android/CTS/game_packages.md"

# 数据库路径 存在哪个用哪个
DB=""
[ -f "$DB1" ] && DB="$DB1"
[ -z "$DB" ] && [ -f "$DB2" ] && DB="$DB2"

if [ -z "$DB" ]; then
  echo "❌ 数据库不存在 请确保已启用游戏助手"
  echo "小米请无视"
  echo "没有适配的风驰游戏请无视"
  exit 1
fi

if [ ! -f "$SQLITE" ]; then
  echo "❌ sqlite3 不存在: $SQLITE"
  exit 1
fi

mkdir -p /storage/emulated/0/Android/CTS

# 清空 MD 文件
: > "$MD"

"$SQLITE" "$DB" "SELECT package_name FROM PackageConfigBean;" | while IFS= read -r pkg; do
  case "$pkg" in
    com.oplus.*|oplus.cosa.*) ;;
    *) echo "$pkg" >> "$MD" ;;
  esac
done

count=$(wc -l < "$MD")
echo "✅ 已更新 $count 个包名: $MD"
cat "$MD"
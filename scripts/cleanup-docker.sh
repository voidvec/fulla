#!/bin/bash

# 显示帮助信息
show_help() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  --all, --clean-images    清理容器、volumes 和镜像"
    echo "  --help, -h               显示此帮助信息"
    echo ""
    echo "默认行为: 只清理容器和 volumes，保留镜像"
    echo ""
    echo "示例:"
    echo "  $0                      # 只清理容器和 volumes"
    echo "  $0 --all               # 清理所有内容（包括镜像）"
    exit 0
}

# 解析参数
CLEAN_IMAGES=false
for arg in "$@"; do
    case $arg in
        --all|--clean-images)
            CLEAN_IMAGES=true
            shift
            ;;
        --help|-h)
            show_help
            ;;
        *)
            echo "❌ 未知参数: $arg"
            echo "使用 --help 查看帮助信息"
            exit 1
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

echo "================================"
echo "Fulla Docker 清理脚本"
echo "================================"
echo ""

# Step 1: 停止并删除所有容器
echo "📦 停止并删除所有容器..."
docker compose -f "$REPO_ROOT/deploy/docker/docker-compose.yml" down --remove-orphans
docker compose -f "$REPO_ROOT/deploy/docker/docker-compose.debug.yml" down --remove-orphans

# Step 2: 删除所有相关的 volumes
echo "🗑️  删除所有相关 volumes..."
# 前 6 个是现行卷名；oauth2-plugin_* 是 v1.9.0 改名前的旧卷，一并清掉
# （含 debug 栈的两个旧卷）。
for vol in fulla_postgres_dev fulla_redis_dev fulla_prometheus_dev \
    fulla_build_cache fulla_postgres_debug fulla_redis_debug \
    oauth2-plugin_postgres_prod oauth2-plugin_redis_prod \
    oauth2-plugin_prometheus_prod oauth2-plugin_build_cache \
    oauth2-plugin_postgres_debug oauth2-plugin_redis_debug; do
    docker volume rm "$vol" 2>/dev/null || echo "  - $vol (不存在或已删除)"
done

# Step 3: 清理镜像（仅在指定参数时执行）
if [ "$CLEAN_IMAGES" = true ]; then
    echo "🖼️  删除项目相关镜像..."
    # 镜像名以 compose 文件为准：debug 镜像的 tag 随版本变化，不在这里写死。
    for img in $(docker compose -f "$REPO_ROOT/deploy/docker/docker-compose.debug.yml" config --images 2>/dev/null | grep '^fulla-backend-debug:'); do
        docker image rm "$img" 2>/dev/null || echo "  - $img (不存在或已删除)"
    done

    echo "🧹 清理悬空镜像和构建缓存..."
    docker image prune -f
    docker builder prune -f
else
    echo "⏭️  跳过镜像清理（使用 --all 参数来清理镜像）"
fi

echo ""
echo "✅ 清理完成！"
echo "📊 当前 Docker 状态:"
echo "  - 容器: $(docker ps -aq | wc -l) 个"
echo "  - 镜像: $(docker images | wc -l) 个"
echo "  - Volumes: $(docker volume ls | wc -l) 个"
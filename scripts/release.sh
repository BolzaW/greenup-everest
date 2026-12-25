#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# ==============================================================================
# greenup-everest - Interactive Release & Tag Script
# ==============================================================================
# Usage: ./scripts/release.sh
#
# Updates project(greenup-everest VERSION ...) in CMakeLists.txt (if needed),
# creates an annotated Git tag vX.Y.Z, and pushes to GitHub to trigger the
# release workflow (.github/workflows/release.yml).
#
# Note: Unlike Cargo projects, CMake's project(... VERSION ...) only accepts
# numeric versions (X.Y.Z), so no post-release "-dev" bump is performed.
# ==============================================================================

set -euo pipefail

# Colors
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
WHITE='\033[1;37m'
GRAY='\033[0;90m'
NC='\033[0m'

# Move to repository root
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

CMAKE_FILE="$REPO_ROOT/CMakeLists.txt"

write_header() {
    local title="$1"
    echo ""
    echo -e "${CYAN}==========================================================${NC}"
    echo -e "${CYAN}  ${title}${NC}"
    echo -e "${CYAN}==========================================================${NC}"
    echo ""
}

get_current_cmake_version() {
    local ver
    ver="$(awk '
        /^project\(greenup-everest/ { in_proj = 1 }
        in_proj && /^[[:space:]]*VERSION[[:space:]]+/ { print $2; exit }
        in_proj && /\)/ { in_proj = 0 }
    ' "$CMAKE_FILE")"
    if [[ -z "$ver" ]]; then
        echo -e "${RED}Error: Unable to read VERSION from CMakeLists.txt${NC}" >&2
        exit 1
    fi
    printf '%s' "$ver"
}

set_project_version() {
    local new_version="$1"
    awk -v ver="$new_version" '
        /^project\(greenup-everest/ { in_proj = 1 }
        in_proj && /^[[:space:]]*VERSION[[:space:]]+/ {
            sub(/VERSION[[:space:]]+[^[:space:])]+/, "VERSION " ver)
            in_proj = 0
        }
        in_proj && /\)/ { in_proj = 0 }
        { print }
    ' "$CMAKE_FILE" > "${CMAKE_FILE}.tmp" && mv "${CMAKE_FILE}.tmp" "$CMAKE_FILE"
}

write_header "greenup-everest - GitHub Release Assistant"

# Check current branch and working tree status
CURRENT_BRANCH="$(git rev-parse --abbrev-ref HEAD)"
CURRENT_VERSION="$(get_current_cmake_version)"
DEFAULT_RELEASE_VERSION="$CURRENT_VERSION"

echo -ne "Current branch : "
echo -e "${YELLOW}${CURRENT_BRANCH}${NC}"
echo -ne "Current version: "
echo -e "${YELLOW}${CURRENT_VERSION}${NC}"
echo ""

if [[ "$CURRENT_BRANCH" != "main" ]]; then
    echo -e "${YELLOW}Warning: You are on branch '${CURRENT_BRANCH}', not 'main'.${NC}"
    read -r -p "Do you want to continue anyway? [y/N]: " CONTINUE_BRANCH
    if [[ ! "$CONTINUE_BRANCH" =~ ^[yY]$ ]]; then
        echo -e "${RED}Aborted.${NC}"
        exit 1
    fi
    echo ""
fi

DIRTY_FILES="$(git status --porcelain)"
if [[ -n "$DIRTY_FILES" ]]; then
    echo -e "${YELLOW}Warning: Working tree contains uncommitted changes:${NC}"
    git status --short
    echo ""
    read -r -p "Do you want to continue anyway? [y/N]: " CONTINUE_DIRTY
    if [[ ! "$CONTINUE_DIRTY" =~ ^[yY]$ ]]; then
        echo -e "${RED}Aborted. Please commit or stash your changes first.${NC}"
        exit 1
    fi
    echo ""
fi

# ------------------------------------------------------------------------------
# 1) Ask which version to release
# ------------------------------------------------------------------------------
read -r -p "1) Which version do you want to release? (Press Enter for '$DEFAULT_RELEASE_VERSION'): " INPUT_VERSION
if [[ -z "${INPUT_VERSION// /}" ]]; then
    RELEASE_VERSION="$DEFAULT_RELEASE_VERSION"
else
    # Trim whitespace and strip leading 'v'/'V' if provided
    RELEASE_VERSION="$(printf '%s' "$INPUT_VERSION" | sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//; s/^[vV]//')"
fi

if [[ ! "$RELEASE_VERSION" =~ ^([0-9]+)\.([0-9]+)\.([0-9]+)$ ]]; then
    echo -e "${RED}Error: Invalid version format '$RELEASE_VERSION'. Expected: X.Y.Z (e.g. 0.1.0)${NC}"
    exit 1
fi

# ------------------------------------------------------------------------------
# 2) Confirm tag name
# ------------------------------------------------------------------------------
DEFAULT_TAG="v${RELEASE_VERSION}"
read -r -p "2) Confirm tag name '$DEFAULT_TAG'? ([Y/n] or enter a custom tag): " CONFIRM_TAG

if [[ -z "${CONFIRM_TAG// /}" || "$CONFIRM_TAG" =~ ^[yY]$ ]]; then
    TAG_NAME="$DEFAULT_TAG"
elif [[ "$CONFIRM_TAG" =~ ^[nN]$ ]]; then
    read -r -p "   Enter desired tag name (e.g. v$RELEASE_VERSION): " CUSTOM_TAG
    CUSTOM_TAG="$(printf '%s' "$CUSTOM_TAG" | sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//')"
    if [[ -z "$CUSTOM_TAG" ]]; then
        echo -e "${RED}Aborted: No tag name provided.${NC}"
        exit 1
    fi
    TAG_NAME="$CUSTOM_TAG"
else
    TAG_NAME="$(printf '%s' "$CONFIRM_TAG" | sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//')"
fi

# Check if tag already exists locally
if [[ -n "$(git tag -l "$TAG_NAME")" ]]; then
    echo -e "${RED}Error: Tag '$TAG_NAME' already exists locally!${NC}"
    echo -e "${YELLOW}   Delete it with 'git tag -d $TAG_NAME' if you want to recreate it.${NC}"
    exit 1
fi

# ------------------------------------------------------------------------------
# 3 & 4) Update CMakeLists.txt version (if needed) & create Git tag
# ------------------------------------------------------------------------------
echo ""
echo -e "${CYAN}3) Updating CMakeLists.txt version to '$RELEASE_VERSION'...${NC}"
set_project_version "$RELEASE_VERSION"

RELEASE_COMMIT_CREATED=false
if [[ -n "$(git status --porcelain CMakeLists.txt)" ]]; then
    git add CMakeLists.txt
    git commit -m "chore(release): prepare $TAG_NAME"
    RELEASE_COMMIT_CREATED=true
    echo -e "${GREEN}   -> Release commit created (version $RELEASE_VERSION).${NC}"
else
    echo -e "${GREEN}   -> CMakeLists.txt is already at version $RELEASE_VERSION (no commit needed).${NC}"
fi

echo -e "${CYAN}4) Creating Git tag '$TAG_NAME'...${NC}"
git tag -a "$TAG_NAME" -m "Release $TAG_NAME"
echo -e "${GREEN}   -> Tag '$TAG_NAME' created locally on $(git rev-parse --short HEAD).${NC}"

# ------------------------------------------------------------------------------
# 5) Ask confirmation to publish release on GitHub
# ------------------------------------------------------------------------------
echo ""
echo -e "${GRAY}----------------------------------------------------------${NC}"
echo -e "${WHITE}  Summary before publishing to GitHub:${NC}"
echo -e "${GREEN}  • Release version : $RELEASE_VERSION${NC}"
echo -e "${GREEN}  • Git tag         : $TAG_NAME${NC}"
echo -e "${YELLOW}  • Branch          : $CURRENT_BRANCH${NC}"
echo -e "${CYAN}  • Commit          : $(git rev-parse --short HEAD)${NC}"
echo -e "${GRAY}----------------------------------------------------------${NC}"
echo ""

read -r -p "5) Confirm GitHub release publication (push branch and tag '$TAG_NAME')? [y/N]: " CONFIRM_PUSH
if [[ ! "$CONFIRM_PUSH" =~ ^[yY]$ ]]; then
    echo ""
    echo -e "${YELLOW}Cancellation requested: cleaning up local tag...${NC}"
    git tag -d "$TAG_NAME" >/dev/null
    if [[ "$RELEASE_COMMIT_CREATED" == true ]]; then
        git reset --mixed HEAD~1 >/dev/null
        git checkout HEAD -- CMakeLists.txt >/dev/null
        echo -e "${YELLOW}   -> Release commit reverted (back to $CURRENT_VERSION).${NC}"
    fi
    echo -e "${RED}Aborted cleanly. No changes were pushed to GitHub.${NC}"
    exit 0
fi

# ------------------------------------------------------------------------------
# 6) Push branch and tag to GitHub
# ------------------------------------------------------------------------------
echo ""
echo -e "${CYAN}6) Pushing branch '$CURRENT_BRANCH' and tag '$TAG_NAME' to GitHub...${NC}"
git push origin "$CURRENT_BRANCH"
git push origin "$TAG_NAME"

write_header "Operation completed successfully!"
echo -e "${GREEN}  • Published release : $TAG_NAME (version $RELEASE_VERSION)${NC}"
echo -e "${YELLOW}  • CI / Release run  : https://github.com/BolzaW/greenup-everest/actions${NC}"
echo -e "${CYAN}  • GitHub Releases   : https://github.com/BolzaW/greenup-everest/releases${NC}"
echo ""

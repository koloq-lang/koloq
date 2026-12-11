#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The Homebrew formula of a published build, for the tap koloq-lang/homebrew-tap.
#
#   install/homebrew.sh <tag> <SHA256SUMS> > Formula/koloq.rb
#   install/homebrew.sh --runtime <tag> <SHA256SUMS> > Formula/koloq-runtime.rb
#
# The formula installs the toolchain (koloq), or Koloq Runtime (koloq-runtime), of the release <tag> (b<N>) -- macOS universal, Linux x86_64
# or arm64 -- whole under the keg's libexec, and links its commands into Homebrew's bin: the
# VM finds the toolchain from its own path, links resolved, so it needs no variable. The archives
# and their SHA-256 are those SHA256SUMS lists (the release's, signed). The skills for coding
# agents are linked by the user (`koloq skills install --user`, the caveats say so): a
# formula's post_install cannot write outside Homebrew's prefix.
#
#   brew install koloq-lang/tap/koloq          (or koloq-lang/tap/koloq-runtime)
#
# The toolchain holds the runtime's commands too: each formula conflicts with the other.
#########################################################################################
set -euo pipefail
RUNTIME=0
if [ "${1:-}" = --runtime ]; then RUNTIME=1; shift; fi
TAG="${1:?usage: install/homebrew.sh [--runtime] <tag> <SHA256SUMS>}"
SUMS="${2:?usage: install/homebrew.sh [--runtime] <tag> <SHA256SUMS>}"
RELEASES="${KOLOQ_RELEASES:-https://github.com/koloq-lang/koloq/releases}"
if [ "$RUNTIME" = 1 ]; then
    PRODUCT=koloq-runtime; CLASS=KoloqRuntime; OTHER=koloq
    DESC="Koloq Runtime: runs Koloq programs and applications"
else
    PRODUCT=koloq; CLASS=Koloq; OTHER=koloq-runtime
    DESC="Koloq Development Kit: compiler, virtual machine, package manager and tools"
fi

# archive <target>: "<sha256> <file>" of the product's archive for that target.
archive() {
    local line
    line="$(sed 's/ \*/  /' "$SUMS" | awk -v t="$1" -v p="$PRODUCT" '$2 ~ "^" p "-[0-9].*-" t "\\.tar\\.gz$" {print $1, $2; exit}')"
    [ -n "$line" ] || { echo "homebrew: no $PRODUCT for $1 in $SUMS" >&2; exit 1; }
    printf '%s\n' "$line"
}
read -r MAC_SHA MAC_FILE <<<"$(archive macos-universal)"
read -r LX_SHA LX_FILE <<<"$(archive linux-x86_64)"
read -r LA_SHA LA_FILE <<<"$(archive linux-arm64)"
VERSION="${MAC_FILE#"$PRODUCT"-}"
VERSION="${VERSION%-macos-universal.tar.gz}"
# The build in the version, as `--version` shows it (1.0.0-rc.2+b36): two builds of a version are
# two versions to the package manager, each an upgrade of the one before.
case "$TAG" in b[0-9]*) case "$VERSION" in *+b*|*-b*) ;; *) VERSION="$VERSION+$TAG" ;; esac ;; esac
URL="$RELEASES/download/$TAG"

# What each product's formula says and checks beyond the archives.
if [ "$RUNTIME" = 1 ]; then
    CAVEATS=""
    TEST='  test do
    assert_match version.to_s, shell_output("#{bin}/kqvm --version")
    assert_match version.to_s, shell_output("#{bin}/kqapp --version")
  end'
else
    CAVEATS='  def caveats
    <<~TEXT
      The skills for coding agents (Claude Code, Codex, Gemini CLI...) are linked with:
        koloq skills install --user
    TEXT
  end

'
    TEST='  test do
    assert_match version.to_s, shell_output("#{bin}/kqvm --version")
    (testpath/"hello.kq").write <<~KQ
      program hello

      import io

      fn main() {
          io.println("hello from Koloq")
      }
    KQ
    system bin/"kqc", "hello.kq", "-d", ".", "--kqx", "hello.kqx"
    assert_equal "hello from Koloq\n", shell_output("#{bin}/kqvm hello.kqx")
  end'
fi

cat <<EOF
# The formula of $PRODUCT, written by install/homebrew.sh in koloq-lang/koloq at each
# release: do not edit it here.
class $CLASS < Formula
  desc "$DESC"
  homepage "https://koloq.org"
  version "$VERSION"
  license any_of: ["MIT", "Apache-2.0"]

  on_macos do
    url "$URL/$MAC_FILE"
    sha256 "$MAC_SHA"
  end
  on_linux do
    on_intel do
      url "$URL/$LX_FILE"
      sha256 "$LX_SHA"
    end
    on_arm do
      url "$URL/$LA_FILE"
      sha256 "$LA_SHA"
    end
  end

  conflicts_with "$OTHER", because: "the toolchain holds the runtime's commands too"

  def install
    libexec.install Dir["*"]
    # The commands: every program of bin, not the launchers' .launch files, the launcher
    # itself or the tools' bytecode (bin/kqx).
    (libexec/"bin").children.each do |f|
      next if f.directory? || f.extname == ".launch" || f.basename.to_s == "koloq-launcher"
      bin.install_symlink f if f.executable?
    end
  end

${CAVEATS}${TEST}
end
EOF

# platform: host-agnostic
# Sourced. lay_skeleton FIXTURE_DIR DEST_DIR: copies FIXTURE_DIR/project.xcodeproj into DEST_DIR and lays out
# FIXTURE_DIR/skeleton.txt beneath it, one relative path per line, a directory where the line ends in /, an empty
# file otherwise. Returns non-zero on any failure, an absolute path or a .. component among them.
lay_skeleton() {
  _ls_fx=$1 _ls_dest=$2
  mkdir -p "$_ls_dest" && cp -R "$_ls_fx/project.xcodeproj" "$_ls_dest/" || return 1
  while IFS= read -r _ls_p || [ -n "$_ls_p" ]; do
    case $_ls_p in
      '' | /* | .. | ../* | */.. | */../*) echo "lay_skeleton: $_ls_fx/skeleton.txt: refusing path '$_ls_p'" >&2; return 1 ;;
      */) mkdir -p "$_ls_dest/$_ls_p" || return 1 ;;
      */*) mkdir -p "$_ls_dest/${_ls_p%/*}" && : >"$_ls_dest/$_ls_p" || return 1 ;;
      *) : >"$_ls_dest/$_ls_p" || return 1 ;;
    esac
  done <"$_ls_fx/skeleton.txt" || return 1
}

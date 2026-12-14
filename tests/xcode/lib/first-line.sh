# platform: host-agnostic
# Sourced.
# first_line PLAIN CENSUS: 0 when CENSUS, --all-refusals' line 1, is PLAIN, the plain run's refusal, but for the
# settings refused through it and, where PLAIN names a language, the others that line blocks, in their order.
first_line() {
  _p=$1 _c=$2
  case $_c in (*' (also refused through it: '*')') _c=${_c% (also refused through it: *)} ;; esac
  [ "$_c" = "$_p" ] && return 0
  for _l in objective-c++ objective-c c++ c; do
    case $_p in ("drydock-xcode: target "*", $_l: "*) ;; (*) continue ;; esac
    _h=${_p%%", $_l: "*}", $_l"
    _r=${_p#"$_h"}
    case $_c in ("$_h"*) _tl=${_c#"$_h"} ;; (*) continue ;; esac
    while :; do
      case $_tl in
        (', objective-c++'[,:]*) _tl=${_tl#', objective-c++'} ;;
        (', objective-c'[,:]*) _tl=${_tl#', objective-c'} ;;
        (', c++'[,:]*) _tl=${_tl#', c++'} ;;
        (', c'[,:]*) _tl=${_tl#', c'} ;;
        (*) break ;;
      esac
    done
    [ "$_tl" = "$_r" ] && return 0
  done
  return 1
}

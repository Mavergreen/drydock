# Hand-written DWARF for units-driver --sections: perl dwarf5.pl DIR SPEC writes DIR/info, abbrev, str, line and
# line_str. SPEC is perl that calls unit() for each compile unit and table() for each line table, in section order.
use strict; use warnings; no warnings "portable";
our ($info, $line, $str, $line_str) = ('', '', "\0", "\0");
sub uleb { my ($v, $r) = (shift, ''); do { my $b = $v & 127; $v >>= 7; $r .= chr($v ? $b | 128 : $b) } while $v; $r }
sub sleb { my ($v, $r) = (shift, ''); for (1 .. 9) { my $b = $v & 127; $v = int(($v - $b) / 128); $r .= chr($b | 128) } $r . chr($v < 0 ? 127 : 0) }
# seq(ADDR, [DELTA, LINE, COL]..., END): rows DELTA after the one before, then an end_sequence at ADDR + END. A row's
# DELTA may be negative: the address is set again. END undef leaves the sequence open.
sub seq {
  my ($base, @rows) = @_;
  my $end = pop @rows;
  my ($at, $l) = ($base, 1);
  my $p = "\0\x09\x02" . pack('Q<', $at);
  for (@rows) {
    my ($d, $line, $col) = @$_;
    $at += $d;
    $p .= $d < 0 ? "\0\x09\x02" . pack('Q<', $at) : "\x02" . uleb($d);
    $p .= "\x03" . sleb($line - $l) . "\x05" . uleb($col) . "\x01";
    $l = $line;
  }
  $p .= "\x02" . uleb($base + $end - $at) . "\0\x01\x01" if defined $end;
  $p
}
# table([MD5|undef...], PROGRAM...): one DWARF 5 table, a file for each MD5 (a letter, repeated), without the MD5
# field when the list is empty of them. Returns its offset.
sub table {
  my ($files, @prog) = @_;
  my $md5 = grep { defined } @$files;
  my $h = $md5 ? "\x03\x01\x08\x02\x0b\x05\x1e" : "\x02\x01\x08\x02\x0b";
  $h .= uleb(scalar @$files) . join '', map { "f\0\0" . ($md5 ? $_ x 16 : '') } @$files;
  formed($h, @prog)
}
# formed(FILES, PROGRAM...): the same, FILES being the file formats' count, the formats, the files' count and the files.
sub formed {
  my ($files, @prog) = @_;
  my $h = "\x01\x01\x01\xfb\x0e\x0d" . "\0\x01\x01\x01\x01\0\0\0\x01\0\0\x01" . "\x01\x01\x08\x01d\0" . $files;
  raw(pack('v', 5) . "\x08\0" . pack('V', length $h) . $h . join '', @prog)
}
sub raw { my $at = length $line; $line .= pack('V', length $_[0]) . $_[0]; $at }
# unit(NAME, OFFSET): a compile unit naming the line table at OFFSET, or none.
sub unit { my ($n, $at) = @_; cu(defined $at ? "\x01$n\0\x10\0" . pack('V', $at) : "\x02$n\0") }
# recorded(NAME, OFFSET, FLAGS): the same, in Objective-C, with the command line at FLAGS in str.
sub recorded { my ($n, $at, $flags) = @_; cu("\x05$n\0\x10" . pack('VV', $at, $flags)) }
sub cu { my $b = pack('v', 5) . "\x01\x08" . pack('V', 0) . $_[0]; $info .= pack('V', length $b) . $b }
my ($dir, $spec) = @ARGV;
eval "$spec; 1" or die $@;
my $abbrev = "\x01\x11\0\x03\x08\x13\x05\x10\x17\0\0" . "\x02\x11\0\x03\x08\0\0" . "\x03\x11\0\x03\x0e\x10\x17\0\0" .
  "\x04\x3c\0\x03\x08\x10\x17\0\0" . "\x05\x11\0\x03\x08\x13\x0b\x10\x17\xe2\x7f\x0e\0\0" . "\0";
my %out = (info => $info, abbrev => $abbrev, str => $str, line => $line, line_str => $line_str);
for (keys %out) { open my $f, '>', "$dir/$_" or die "$dir/$_: $!"; binmode $f; print $f $out{$_}; close $f or die $! }

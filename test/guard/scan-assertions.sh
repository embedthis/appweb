#!/bin/bash
#
#   scan-assertions.sh - Emit every .tst.ts file that can never assert anything
#
#   A file is inert when, after comments are stripped, neither it nor any local helper module it
#   imports contains a call to a TestMe assertion or to tskip(). basic/dir.tst.ts and
#   stress/hugeForm.tst.ts were exactly that: every assertion commented out, ttrue imported and
#   never called, PASS in 30ms.
#
#   Two subtleties, both learned from false positives:
#
#   - Comments are stripped first, with the same perl pass as scan-gates.sh. An assertion inside
#     a commented-out block is not an assertion, and Appweb's comment style carries no leading
#     "*" on continuation lines, so no line-oriented filter can tell them apart.
#
#   - Relative imports are followed one level, in either quote style -- fast/query.tst.ts
#     writes from "./fast" with double quotes where everything else uses single. security/framing.tst.ts, cgi/query.tst.ts and
#     four others assert entirely through shared helpers (./raw, ./cgi, ./fast). They are the
#     best-designed tests in the suite and must not be reported as inert.
#
set -u
TESTDIR="${1:-.}"

#   One perl process scans every file. Forking perl and grep per file took most of the guard's
#   60 second budget on Windows, where process creation is slow.
#
find "$TESTDIR" -name '*.tst.ts' -not -path '*/node_modules/*' -not -path '*/.testme/*' \
    -not -path '*/guard/*' | sort | perl -e '
    use File::Basename;
    my $assertions = qr/\b(ttrue|tfalse|teq|tneq|tmatch|tcontains|tfail|tskip|teqi|tlti|tgti)\s*\(/;

    sub strip {
        my ($path) = @_;
        open(my $fh, "<", $path) or return undef;
        local $/;
        my $text = <$fh>;
        close($fh);
        $text =~ s{/\*.*?\*/}{ my $c = $&; $c =~ s/[^\n]//g; $c }gse;
        $text =~ s{//[^\n]*}{}g;
        return $text;
    }

    sub asserts {
        my $text = strip($_[0]);
        return defined($text) && $text =~ $assertions;
    }

    while (my $f = <STDIN>) {
        chomp($f);
        my $text = strip($f);
        next if defined($text) && $text =~ $assertions;

        #   No direct assertion. Follow relative imports one level before declaring it inert.
        my $found = 0;
        while (defined($text) && $text =~ /from [\x27"](\.[^\x27"]*)[\x27"]/g) {
            my $helper = dirname($f) . "/" . $1 . ".ts";
            if (-f $helper && asserts($helper)) {
                $found = 1;
                last;
            }
        }
        print "$f\n" unless $found;
    }
'

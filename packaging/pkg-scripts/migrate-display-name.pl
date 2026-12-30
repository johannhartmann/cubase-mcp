# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# Run as the console user. Parse records, but patch only the original attribute
# bytes: Cubase preferences include opaque state and use CR line endings.
use strict;
use warnings;
use File::Temp qw(tempfile);

my $home = shift or die "missing home\n";
my $dir = $home;
for ('Library', 'Preferences') {
    $dir .= "/$_";
    exit 0 if -l $dir || !-d $dir;
}
my $uid = '5B7E2A116C4D4F0A9E3B1C770F1A2B3C';
my %legacy = map { $_ => 1 } ('Flow MCP Bridge', 'Cubase MCP');

# Walk complete quoted attributes, so text inside e.g. a note can never
# masquerade as another attribute. Offsets refer to the raw UTF-8 bytes.
sub value_offset {
    my ($p, $old) = @_;
    my $tag = $p->original_string;
    $tag =~ /\A<string\b/gc or die "unexpected element\n";
    while ($tag =~ /\G\s+([^\s=]+)\s*=\s*(["'])(.*?)\2/gcs) {
        next unless $1 eq 'value';
        die "unexpected value encoding\n" unless $3 eq $old;
        return $p->current_byte + $-[3];
    }
    die "missing name attribute\n";
}

sub migrated {
    my ($xml, $cache) = @_;
    return $xml if !grep { index($xml, $_) >= 0 } keys %legacy;
    die "unexpected DTD\n" if $xml =~ /<!DOCTYPE/i;
    require XML::Parser;
    my (@stack, @offsets);
    XML::Parser->new(Handlers => {
        ExternEnt => sub { die "external entity\n" },
        Start => sub {
            my ($p, $tag, %a) = @_;
            my $parent = $stack[-1];
            my $outer = $stack[-2];
            my $key = $a{name} // '';
            my $value = $a{value} // '';
            my $kind = $tag eq 'member' ? $key : '';
            my $frame = {kind => $kind, ids => [], names => []};
            push @stack, $frame;
            if ($cache && $tag eq 'obj' && ($a{class} // '') eq 'VstPlugInfo') {
                @$frame{qw(id label)} = ('uid', 'name');
            } elsif (!$cache && $kind =~ /^ProjectPlugin[0-9]+$/ && $parent &&
                     $parent->{kind} eq 'ProjectPluginDevice') {
                @$frame{qw(id label)} = ('ProjectPluginFuid', 'ProjectPluginName');
            } elsif (!$cache && $kind eq 'Plugin') {
                $frame->{label} = 'Plugin Name';
            }
            return unless $tag eq 'string' && $parent;
            if (defined $parent->{id} && $key eq $parent->{id}) {
                push @{$parent->{ids}}, uc $value;
            } elsif ($key eq 'GUID' && $parent->{kind} eq 'Plugin UID' &&
                     $outer && $outer->{kind} eq 'Plugin') {
                push @{$outer->{ids}}, uc $value;
            } elsif (defined $parent->{label} && $key eq $parent->{label}) {
                my $pos;
                $pos = [value_offset($p, $value), $value] if $legacy{$value};
                push @{$parent->{names}}, $pos;
            }
        },
        End => sub {
            my $f = pop @stack;
            push @offsets, $f->{names}[0] if @{$f->{ids}} == 1 && $f->{ids}[0] eq $uid
                && @{$f->{names}} == 1 && defined $f->{names}[0];
        }
    })->parse($xml);
    for my $entry (sort { $b->[0] <=> $a->[0] } @offsets) {
        my ($pos, $old) = @$entry;
        die "unexpected attribute position\n" unless substr($xml, $pos, length $old) eq $old;
        substr($xml, $pos, length $old) = 'MCP for Cubase';
    }
    return $xml;
}

sub read_file {
    my ($path) = @_;
    open my $in, '<:raw', $path or die "$!";
    local $/;
    my $data = <$in>;
    die "incomplete read\n" unless defined $data && length($data) == -s $in;
    close $in or die "$!";
    return $data;
}

sub write_copy {
    my ($pattern, $data, $temporary) = @_;
    my ($fh, $file) = tempfile($pattern, DIR => $dir, UNLINK => $temporary);
    binmode $fh;
    print {$fh} $data or die "$!";
    close $fh or die "$!";
    return $file;
}

sub require_closed {
    my $running = $ENV{CUBASE_MCP_TEST_CUBASE_RUNNING} // '';
    return if $running eq '0';
    if ($running ne '1') {
        system('/usr/bin/pgrep', '-q', '-u', "$<", '-f', 'Cubase [^/]+\.app/Contents/MacOS/');
        return if $? == 256;
    }
    die "close Cubase and rerun the installer\n";
}

sub migrate {
    my ($name) = @_;
    my $path = "$dir/$name";
    return unless -f $path && !-l $path && -o $path;
    my @stat = stat $path;
    return unless @stat && $stat[3] == 1;
    my $before = read_file($path);
    my $after = migrated($before, $name eq 'VstPlugInfoV4.xml');
    return if $before eq $after;
    die "display name verification failed\n" unless migrated($after, $name eq 'VstPlugInfoV4.xml') eq $after;
    require_closed();
    my $tmp = write_copy('.cubase-mcp-XXXXXX', $after, 1);
    chmod($stat[2] & 0777, $tmp) or die "$!";
    die "temporary file mismatch\n" unless read_file($tmp) eq $after;
    my $backup = write_copy("$name.before-cubase-mcp-XXXXXX", $before, 0);
    require_closed();
    my @now = lstat $path;
    die "preferences changed during installation\n" unless @now && $now[0] == $stat[0] &&
        $now[1] == $stat[1] && $now[3] == 1 && read_file($path) eq $before;
    rename $tmp, $path or die "$!";
    print "Updated MCP for Cubase display name in $name (backup: $backup)\n";
}

my $failed = 0;
my $prefs = $dir;
opendir my $dh, $prefs or die "$!";
for my $folder (sort readdir $dh) {
    next unless $folder =~ /^Cubase (?:Pro |Artist |Elements )?\d+(?:\.\d+)*$/;
    $dir = "$prefs/$folder";
    next if -l $dir || !-d $dir || !-o $dir;
    for my $name ('Defaults.xml', 'VstPlugInfoV4.xml') {
        eval { migrate($name); 1 } or do { warn "$folder/$name: $@"; $failed = 1 };
    }
}
closedir $dh;
exit $failed;

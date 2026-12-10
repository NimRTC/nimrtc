local $/;
my $data = <STDIN>;
$data =~ s/\r\n/\n/g;
$data =~ s/\r//g;
print $data;

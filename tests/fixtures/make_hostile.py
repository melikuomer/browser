# Regenerates tests/fixtures/hostile.html (checked in; this script is how it was made).
#   python3 tests/fixtures/make_hostile.py > tests/fixtures/hostile.html
import sys

parts = []
parts.append("<!doctype html><title>Hostile &bogus; &#0; fixture</title>\n")
parts.append("<p>stray end tags</p></p></div></span></table></li></a>\n")
parts.append("<p>invalid references: &#0; &#xD800; &#x110000; &#99999999999; &#; &#x; &bogus; &amp &copy2 &#150;</p>\n")
parts.append("<b><i>misnested</b> formatting</i>\n")
parts.append("<a href=one>first link<a href=two>nested link</a>\n")
parts.append("<table><td>cell<tr><td>row two<table><tr><td>inner</table></table>\n")
parts.append("<ul><li>unclosed<li>items<ul><li>nested</ul><li>back</ul>\n")
# 10 000 levels of nesting, half of them never closed.
parts.append("<div>" * 5000 + "<span>" * 5000 + "deepest text" + "</div>" * 2500 + "\n")
# A 300 000 byte attribute value.
parts.append('<a href="https://example.com/' + "x" * 300000 + '">huge attribute</a>\n')
parts.append("<p>a NUL \0 byte and bad UTF-8 \xff\xfe here</p>\n")
# Last, because an unclosed quote swallows the rest of the file and drops the tag.
parts.append("<p>after</p><script>var x = '</p>'; // a <script> that never closes\n")
parts.append("<p>unclosed attribute quote <a title='never closed>text\n")
sys.stdout.buffer.write("".join(parts).encode("latin-1"))

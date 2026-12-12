#pragma once

// The index.html of a folder of pictures (race-images/, item-images/; docs/m2-models.md "Race images"): sections of
// pictures, each with a caption, a search box that finds pictures by their words (and for a page of few sections, a
// box a section to show or hide it), and a click that shows one twice its size, the arrows stepping through those the
// search shows. A picture not drawn yet says so.

#include <string>
#include <string_view>
#include <vector>

namespace hailstone::assets {

struct ImageCard {
    std::string file;               // "images/41304.jpg", relative to the page
    std::string title;              // the caption's first line, in bold: "creaturedisplay 41304"
    std::vector<std::string> lines; // the caption's other lines: "scale 1.00"
    std::string find;               // the words the search finds it by (any case)
    std::string video;              // "images/13.webm": played over the picture on hover and in the zoom; empty: none
};

struct ImageSection {
    std::string heading;
    std::vector<ImageCard> cards;
};

// The page: `title` as its heading, `placeholder` in its search box. With `kind_boxes`, a box for each heading (with
// its count of pictures, and All and None buttons) under the search: clearing one hides its pictures, and the browser
// remembers which are cleared. `aspect`: the pictures' width over their height (a spell's strip is 3). All text is
// escaped.
std::string images_page(std::string_view title, std::string_view placeholder, const std::vector<ImageSection>& sections,
                        bool kind_boxes = false, int aspect = 1);

// `text` escaped for HTML.
std::string html_escaped(std::string_view text);

} // namespace hailstone::assets

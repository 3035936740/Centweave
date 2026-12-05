// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Gui.h"
#include <algorithm>
#include <cctype>
#include <cmath>
namespace cw::gui {
namespace {
bool continuation(char c) {return (static_cast<unsigned char>(c) & 0xc0) == 0x80;}
std::size_t previous(const std::string &s, std::size_t i) {
    if(i == 0)return 0;
    --i;
    while(i > 0 && continuation(s[i]))--i;
    return i;
}
std::size_t next(const std::string &s, std::size_t i) {
    if(i >= s.size())return s.size();
    ++i;
    while(i < s.size() && continuation(s[i]))++i;
    return i;
}
bool wordChar(char c) {return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80;}
std::size_t lineStart(const std::string &s, std::size_t i) {
    const auto at = i == 0 ? std::string::npos : s.rfind('\n', i - 1);
    return at == std::string::npos ? 0 : at + 1;
}
std::size_t lineEnd(const std::string &s, std::size_t i) {
    const auto at = s.find('\n', i);
    return at == std::string::npos ? s.size() : at;
}
} // namespace
bool Gui::lcdTextField(std::string_view key, Rect r, std::string &text, Rgba color, std::string_view caption) {
    const LcdStyle style{color, caption};
    return editText(id(key), r, text, false, true, {}, true, &style);
}
bool Gui::editText(Id eid, Rect r, std::string &text, bool multiline, bool enabled,
                   std::string_view placeholder, bool commitOnEnter, const LcdStyle *lcdStyle) {
    const auto &t = theme_;
    const int size = t.fontSize;
    const float lh = float(font_.lineHeight(size));
    const float padX = 5;
    const std::string before = text;
    bool commit = false;
    const bool inputAllowed=textInputAllowed();
    if(!inputAllowed && focused_==eid)unfocus();
    // Focus lost since the last frame (another control was pressed).
    if(editOwner_ == eid && focused_ != eid) {editOwner_ = 0;if(commitOnEnter)commit = true;}
    if(!enabled && focused_ == eid) {focused_ = 0;editOwner_ = 0;}
    const bool openingLcd = lcdStyle && focused_ == eid && editOwner_ != eid && edit_.selectAllOnFocus;
    const auto p = behavior(eid, r, enabled && inputAllowed && !openingLcd);
    if(p.hovered || isActive(eid))setCursor(Cursor::Text);
    auto indexAt = [&](Vec2 m) {
        if (lcdStyle) {
            const auto layout = lcdLayout(r, text, !lcdStyle->caption.empty());
            float pen = layout.x;
            for (std::size_t i = 0; i < text.size(); ++i) {
                const auto width = layout.advance(text[i]);
                if (m.x < pen + width * .5f) return i;
                pen += width;
            }
            return text.size();
        }
        std::size_t start = 0, end = text.size();
        float x0 = r.x + padX - edit_.scroll;
        if(multiline) {
            const int line = std::max(0, int((m.y - r.y - 3 + edit_.scrollY) / lh));
            start = 0;
            for(int k = 0; k < line && start <= text.size(); ++k) {
                const auto nl = text.find('\n', start);
                if(nl == std::string::npos) {start = text.size();break;}
                start = nl + 1;
            }
            start = std::min(start, text.size());
            end = lineEnd(text, start);
            x0 = r.x + padX;
        }
        float pen = x0;
        for(std::size_t i = start; i < end;) {
            std::size_t j = i;
            const float advance = font_.advance(decodeUtf8(text, j), size);
            if(m.x < pen + advance * .5f)return i;
            pen += advance;i = j;
        }
        return end;
    };
    // Focus changes.
    if(focused_ == eid && editOwner_ != eid) {
        editOwner_ = eid;edit_.original = text;edit_.caret = text.size();
        edit_.anchor = edit_.selectAllOnFocus ? 0 : text.size();
        edit_.selectAllOnFocus = false;edit_.scroll = 0;edit_.scrollY = 0;edit_.blinkStart = time_;
    }
    if(p.pressed && enabled) {
        if(focused_ != eid) {
            focused_ = eid;editOwner_ = eid;edit_.original = text;edit_.scroll = 0;edit_.scrollY = 0;
        }
        edit_.caret = indexAt(input_.mouse);
        if(!shift())edit_.anchor = edit_.caret;
        if(p.doubleClicked) {
            std::size_t a = edit_.caret, b = edit_.caret;
            while(a > 0 && wordChar(text[a - 1]))--a;
            while(b < text.size() && wordChar(text[b]))++b;
            if(a == b) {a = 0;b = text.size();}
            edit_.anchor = a;edit_.caret = b;
        }
        edit_.blinkStart = time_;
    } else if(isActive(eid) && p.held) {
        edit_.caret = indexAt(input_.mouse);
    }
    const bool focusedNow = focused_ == eid;
    if(focusedNow && (pressed(0) || pressed(1)) && !r.contains(input_.mouse) && !p.pressed) {
        focused_ = 0;editOwner_ = 0;
        if(commitOnEnter)commit = true;
    }
    if(focused_ == eid) {
        focusSeen_ = true;
        textFocusModal_ = modalStack_.empty()?0:modalStack_.back();
        auto &caret = edit_.caret;
        auto &anchor = edit_.anchor;
        caret = std::min(caret, text.size());anchor = std::min(anchor, text.size());
        auto selection = [&] {return std::pair{std::min(caret, anchor), std::max(caret, anchor)};};
        auto eraseSelection = [&] {
            auto [a, b] = selection();
            if(a == b)return false;
            text.erase(a, b - a);caret = anchor = a;
            return true;
        };
        auto insert = [&](std::string_view s) {
            std::string clean;
            for(char c : s) {
                if(c == '\r')continue;
                if(c == '\n' && !multiline)continue;
                if(c == '\t' && !multiline)continue;
                if(static_cast<unsigned char>(c) < 32 && c != '\n' && c != '\t')continue;
                clean += c;
            }
            if(clean.empty())return;
            if (lcdStyle) {
                const auto [a, b] = selection();
                if (text.size() - (b - a) + clean.size() > 16 ||
                    std::any_of(clean.begin(), clean.end(), [](char c) {return (c < '0' || c > '9') && c != '.';})) return;
            }
            eraseSelection();
            text.insert(caret, clean);
            caret += clean.size();anchor = caret;
        };
        auto move = [&](std::size_t to, bool extend) {caret = to;if(!extend)anchor = caret;edit_.blinkStart = time_;};
        if(!input_.text.empty() && (!input_.textOwner || input_.textOwner==eid))insert(input_.text);
        for(unsigned m : {ModNone, ModShift}) {
            const bool ext = m == ModShift;
            if(key(Key::Left, m)) {auto [a, b] = selection();move(!ext && a != b ? a : previous(text, caret), ext);}
            if(key(Key::Right, m)) {auto [a, b] = selection();move(!ext && a != b ? b : next(text, caret), ext);}
            if(key(Key::Left, m | ModCtrl)) {std::size_t i = caret;while(i > 0 && !wordChar(text[i - 1]))--i;while(i > 0 && wordChar(text[i - 1]))--i;move(i, ext);}
            if(key(Key::Right, m | ModCtrl)) {std::size_t i = caret;while(i < text.size() && !wordChar(text[i]))++i;while(i < text.size() && wordChar(text[i]))++i;move(i, ext);}
            if(key(Key::Home, m))move(multiline ? lineStart(text, caret) : 0, ext);
            if(key(Key::End, m))move(multiline ? lineEnd(text, caret) : text.size(), ext);
            if(key(Key::Home, m | ModCtrl))move(0, ext);
            if(key(Key::End, m | ModCtrl))move(text.size(), ext);
            if(multiline) {
                auto vertical = [&](int direction) {
                    const auto start = lineStart(text, caret);
                    const float x = font_.measure(std::string_view(text).substr(start, caret - start), size);
                    std::size_t target;
                    if(direction < 0) {
                        if(start == 0)return std::size_t(0);
                        target = lineStart(text, start - 1);
                    } else {
                        const auto end = lineEnd(text, caret);
                        if(end >= text.size())return text.size();
                        target = end + 1;
                    }
                    const auto end = lineEnd(text, target);
                    float pen = 0;
                    for(std::size_t i = target; i < end;) {
                        std::size_t j = i;
                        const float a = font_.advance(decodeUtf8(text, j), size);
                        if(x < pen + a * .5f)return i;
                        pen += a;i = j;
                    }
                    return end;
                };
                if(key(Key::Up, m))move(vertical(-1), ext);
                if(key(Key::Down, m))move(vertical(1), ext);
            }
        }
        if(key(Key::Backspace) || key(Key::Backspace, ModShift)) {
            if(!eraseSelection() && caret > 0) {const auto p0 = previous(text, caret);text.erase(p0, caret - p0);caret = anchor = p0;}
            edit_.blinkStart = time_;
        }
        if(key(Key::Backspace, ModCtrl)) {
            if(!eraseSelection()) {std::size_t i = caret;while(i > 0 && !wordChar(text[i - 1]))--i;while(i > 0 && wordChar(text[i - 1]))--i;text.erase(i, caret - i);caret = anchor = i;}
        }
        if(key(Key::Delete)) {
            if(!eraseSelection() && caret < text.size()) {const auto n = next(text, caret);text.erase(caret, n - caret);}
            edit_.blinkStart = time_;
        }
        if(key(Key::A, ModCtrl)) {anchor = 0;caret = text.size();}
        if(key(Key::C, ModCtrl)) {auto [a, b] = selection();if(a != b)setClipboard(text.substr(a, b - a));}
        if(key(Key::X, ModCtrl)) {auto [a, b] = selection();if(a != b) {setClipboard(text.substr(a, b - a));eraseSelection();}}
        if(key(Key::V, ModCtrl))insert(clipboard());
        if(multiline && (key(Key::Tab)))insert("\t");
        if(key(Key::Enter) || key(Key::Enter, ModShift)) {
            if(multiline)insert("\n");
            else {focused_ = 0;editOwner_ = 0;commit = true;}
        }
        if(multiline && key(Key::Enter, ModCtrl)) {focused_ = 0;editOwner_ = 0;commit = true;}
        if(key(Key::Escape)) {
            text = edit_.original;
            focused_ = 0;editOwner_ = 0;
            return !commitOnEnter && text != before;
        }
        if(!multiline && key(Key::Tab)) {focused_ = 0;editOwner_ = 0;commit = true;}
    }
    // ---- drawing
    const bool focus = focused_ == eid;
    if (lcdStyle) {
        const double blink = std::fmod(time_ - edit_.blinkStart, 1.06);
        drawLcd(r, text, *lcdStyle, edit_.anchor, edit_.caret, focus, blink < .53);
        if (focus) {
            textEntryRect_ = r;
            textEntryCursor_ = lcdLayout(r, text, !lcdStyle->caption.empty()).xAt(text, edit_.caret) - r.x;
            requestRedraw(.53 - std::fmod(blink, .53));
        }
        return commit;
    }
    const bool composing=focus && !input_.focusLost && input_.textOwner==eid &&
        !input_.composition.empty();
    const auto insertion=composing?std::min(edit_.caret,edit_.anchor):edit_.caret;
    const auto replacementEnd=composing?std::max(edit_.caret,edit_.anchor):edit_.caret;
    const auto &composition=input_.composition;
    auto advanceComposition=[&](std::size_t offset,int characters){
        while(characters>0 && offset<composition.size()){
            offset=next(composition,offset);
            --characters;
        }
        return offset;
    };
    const auto compositionCursor=!composing?0:input_.compositionStart<0?
        composition.size():advanceComposition(0,input_.compositionStart);
    const auto compositionSelectionEnd=composing?
        advanceComposition(compositionCursor,input_.compositionLength):0;
    auto drawComposition=[&](float x,float y,float height){
        const auto &value=composition;
        const auto first=compositionCursor,last=compositionSelectionEnd;
        const auto width=font_.measure(value,size);
        const auto startX=x+font_.measure(std::string_view(value).substr(0,first),size);
        const auto endX=startX+font_.measure(std::string_view(value).substr(first,last-first),size);
        dl().fill({x,y,width+1,height},t.field);
        if(last>first)dl().fill({startX,y,endX-startX,height},withAlpha(t.accent,.45f));
        dl().text(font_,x,y,value,t.fieldText,size);
        dl().fill({x,y+height-1,width,1},t.accent);
        dl().fill({startX,y,1,height-1},t.textBright);
        textEntryCursor_=std::clamp(startX-r.x,0.f,std::max(0.f,r.w));
    };
    if(focus)textEntryRect_ = r;
    dl().fill(r, t.field);
    dl().stroke(r, focus ? t.fieldFocus : p.hovered ? t.borderLight : t.fieldBorder);
    pushClip(r.shrink(1));
    const Rgba textColor = enabled ? t.fieldText : t.textDisabled;
    if(text.empty() && !focus && !placeholder.empty())
        dl().textIn(font_, r.shrink(padX, 0), placeholder, t.placeholder, size);
    if(!multiline) {
        const float caretX = font_.measure(std::string_view(text).substr(0, std::min(insertion, text.size())), size);
        if(focus) {
            const float visibleWidth = r.w - 2 * padX;
            if(caretX - edit_.scroll > visibleWidth)edit_.scroll = caretX - visibleWidth;
            if(caretX - edit_.scroll < 0)edit_.scroll = caretX;
            edit_.scroll = std::max(0.f, edit_.scroll);
        }
        const float x0 = r.x + padX - (focus ? edit_.scroll : 0);
        if(focus)textEntryCursor_ = std::clamp(x0 + caretX - r.x, 0.f, std::max(0.f,r.w));
        const float baseTop = std::floor(r.cy()) + float(font_.centerBaseline(size)) - float(font_.ascent(size));
        if(focus && !composing && edit_.caret != edit_.anchor) {
            const auto a = std::min(edit_.caret, edit_.anchor), b = std::max(edit_.caret, edit_.anchor);
            const float xa = font_.measure(std::string_view(text).substr(0, a), size), xb = font_.measure(std::string_view(text).substr(0, b), size);
            dl().fill({x0 + xa, r.y + 3, xb - xa, r.h - 6}, withAlpha(t.accent, .45f));
        }
        if(composing){
            const std::string_view committed(text);
            dl().text(font_,x0,baseTop,committed.substr(0,insertion),textColor,size);
            drawComposition(x0+caretX,baseTop,lh);
            dl().text(font_,x0+caretX+font_.measure(input_.composition,size),baseTop,
                committed.substr(replacementEnd),textColor,size);
        }else dl().text(font_,x0,baseTop,text,textColor,size);
        if(!composing && focus && std::fmod(time_ - edit_.blinkStart, 1.06) < .53)
            dl().fill({std::round(x0 + caretX), r.y + 4, 1, r.h - 8}, t.textBright);
    } else {
        // Lay out the preview with the selected bytes replaced, so an IME
        // edit spanning hard line breaks moves the remaining lines as well.
        std::string preview;
        if(composing){
            preview=text;
            preview.replace(insertion,replacementEnd-insertion,composition);
        }
        const auto &display=composing?preview:text;
        const auto displayCaret=composing?insertion+compositionCursor:edit_.caret;
        if(focus) {
            const float caretY=float(std::count(display.begin(),display.begin()+displayCaret,'\n'))*lh;
            if(caretY - edit_.scrollY > r.h - lh - 6)edit_.scrollY = caretY - (r.h - lh - 6);
            if(caretY < edit_.scrollY)edit_.scrollY = caretY;
        }
        if(hoverable(r) && wheel().y != 0) {edit_.scrollY = std::max(0.f, edit_.scrollY - wheel().y * lh * 3);consumeWheel();}
        const float scrollY = focus ? edit_.scrollY : 0;
        float y = r.y + 3 - scrollY;
        std::size_t start = 0;
        const auto a = std::min(edit_.caret, edit_.anchor), b = std::max(edit_.caret, edit_.anchor);
        while(start <= display.size()) {
            const auto end = lineEnd(display, start);
            if(y + lh >= r.y && y <= r.bottom()) {
                const std::string_view line(display.data() + start, end - start);
                const auto xAt=[&](std::size_t offset){
                    return r.x+padX+font_.measure(line.substr(0,offset-start),size);
                };
                auto markComposition=[&](std::size_t first,std::size_t last,float top,float height,Rgba color){
                    first=std::max(first,start);
                    last=std::min(last,end);
                    if(first<last)dl().fill({xAt(first),top,xAt(last)-xAt(first),height},color);
                };
                if(composing){
                    markComposition(insertion+compositionCursor,insertion+compositionSelectionEnd,y,lh,withAlpha(t.accent,.45f));
                }else if(focus && a != b && b >= start && a <= end) {
                    const float xa = xAt(std::max(a,start));
                    const float xb = xAt(std::min(b,end)) + (b > end ? 4.f : 0.f);
                    dl().fill({xa,y,xb-xa,lh},withAlpha(t.accent,.45f));
                }
                dl().text(font_,r.x+padX,y,line,textColor,size);
                if(composing)markComposition(insertion,insertion+composition.size(),y+lh-1,1,t.accent);
                if(focus && displayCaret>=start && displayCaret<=end) {
                    const float cx=xAt(displayCaret);
                    textEntryRect_={r.x,y,r.w,lh};
                    textEntryCursor_=std::clamp(cx-r.x,0.f,std::max(0.f,r.w));
                    if(composing || std::fmod(time_-edit_.blinkStart,1.06)<.53)
                        dl().fill({std::round(cx),y+1,1,lh-2},t.textBright);
                }
            }
            if(end >= display.size())break;
            start = end + 1;y += lh;
        }
    }
    popClip();
    if(focus)requestRedraw(.53 - std::fmod(time_ - edit_.blinkStart, .53));
    if(commitOnEnter)return commit;
    return text != before;
}
} // namespace cw::gui

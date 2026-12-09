.pragma library

// Word-wrapped labels (v0.6.5): a word too long for a line of `width` is
// cut with "…" instead of being broken mid-word or running past the edge.
// Labels are one line: line breaks and tabs become spaces.
function flat(text) {
    return (text || "").replace(/[\r\n\t]+/g, " ")
}

function fitWords(text, metrics, width) {
    text = flat(text)
    if (!(width > 0) || width === Infinity)
        return text
    // Only plain spaces break a line, as they do for Text.WordWrap.
    return text.split(/( +)/).map(part => {
        if (/^ *$/.test(part) || metrics.advanceWidth(part) <= width)
            return part
        return metrics.elidedText(part, Qt.ElideRight, width)
    }).join("")
}

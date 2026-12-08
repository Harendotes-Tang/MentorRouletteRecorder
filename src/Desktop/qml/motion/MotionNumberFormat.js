.pragma library

// The digits needed to show decimal steps and endpoints, including 0.25 and
// values written in scientific notation. The value is first rounded to 12
// significant digits, so a step the host computed (0.7 / 10 is
// 0.06999999999999999) counts as the decimal it stands for (2 places, not 17).
function decimalPlaces(value) {
    if (!isFinite(value) || value === 0)
        return 0
    const parts = Number(Math.abs(value).toPrecision(12)).toExponential().split("e")
    const fraction = parts[0].length > 1 ? parts[0].length - 2 : 0
    return Math.max(0, fraction - Number(parts[1]))
}

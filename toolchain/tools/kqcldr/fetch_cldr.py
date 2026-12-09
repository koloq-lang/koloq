#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""
Fetch the CLDR data of the standard library's locales, reduced to what `locale` and
`i18n` read, into std/locale/cldr/ -- the source koloq-cldr compiles into
locale's resources/cldr.ncdat (build/build_tools.sh).

The data is the official CLDR JSON release (unicode-org/cldr-json, the npm packages
cldr-core, cldr-numbers-full and cldr-dates-full), fully resolved, at the version
below; nothing is written by hand. The layout is CLDR's own, so koloq-cldr reads it as a
CLDR tree:

    main/<tag>/numbers.json        symbols, number patterns, grouping (latn)
    main/<tag>/currencies.json     currency symbols and names
    main/<tag>/ca-gregorian.json   month, day, era and day-period names, date/time patterns
    supplemental/plurals.json      cardinal plural rules
    supplemental/dayPeriods.json   the flexible day periods (pattern letter B)
    supplemental/currencyData.json currency fraction digits
    supplemental/likelySubtags.json, parentLocales.json   the fallback chain

Run it to change the version or the set of locales, then rebuild the tools; the
result is committed. It needs the network (cdn.jsdelivr.net).

    python3 toolchain/tools/kqcldr/fetch_cldr.py
"""

import json
import os
import shutil
import sys
import urllib.request

CLDR_VERSION = "47.0.0"
CDN = "https://cdn.jsdelivr.net/npm"

# The locales of the dataset: CLDR identifiers. A "default content" locale (de-DE,
# en-US, fr-FR, zh-CN...) has no entry of its own: `locale` finds it through the
# parent chain (de-DE -> de).
LOCALES = [
    "ar", "cs", "da", "de", "el", "en", "en-GB", "es", "fi", "fr", "fr-CA", "he", "hi",
    "id", "it", "ja", "ko", "nl", "no", "pl", "pt", "pt-PT", "ru", "sv", "th", "tr",
    "uk", "vi", "zh", "zh-Hant",
]

# The currencies whose names (CurrencyDisplay.NAME) the dataset keeps: those of its
# locales' regions and the most traded ones. Every currency keeps its symbol; NAME
# writes the code of one that is not listed. The names are three quarters of CLDR's
# currency data.
NAMED_CURRENCIES = [
    "AED", "ARS", "AUD", "BRL", "CAD", "CHF", "CLP", "CNY", "COP", "CZK", "DKK", "EGP",
    "EUR", "GBP", "HKD", "HUF", "IDR", "ILS", "INR", "JPY", "KRW", "MXN", "MYR", "NOK",
    "NZD", "PHP", "PLN", "RON", "RUB", "SAR", "SEK", "SGD", "THB", "TRY", "TWD", "UAH",
    "USD", "VND", "ZAR",
]

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.normpath(os.path.join(HERE, "..", "..", "lib", "std", "locale", "cldr"))


def fetch(package, path):
    url = f"{CDN}/{package}@{CLDR_VERSION}/{path}"
    for attempt in range(4):
        try:
            with urllib.request.urlopen(url, timeout=30) as resp:
                return json.load(resp)
        except OSError as e:
            if attempt == 3:
                raise SystemExit(f"fetch_cldr: cannot fetch {url}: {e}")
            print(f"  retrying {url} ({e})", file=sys.stderr)


def write(rel, data):
    path = os.path.join(OUT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, ensure_ascii=False, indent=1, sort_keys=True)
        f.write("\n")


def pick(d, keys):
    return {k: d[k] for k in keys if k in d}


def numbers(tag):
    src = fetch("cldr-numbers-full", f"main/{tag}/numbers.json")
    n = src["main"][tag]["numbers"]
    keep = pick(n, ["minimumGroupingDigits"])
    keep["symbols-numberSystem-latn"] = pick(
        n["symbols-numberSystem-latn"], ["decimal", "group", "percentSign", "plusSign", "minusSign"])
    for kind in ("decimalFormats", "percentFormats"):
        keep[f"{kind}-numberSystem-latn"] = pick(n[f"{kind}-numberSystem-latn"], ["standard"])
    cur = n["currencyFormats-numberSystem-latn"]
    keep["currencyFormats-numberSystem-latn"] = pick(
        cur, ["standard", "currencySpacing"] + [k for k in cur if k.startswith("unitPattern-count-")])
    return {"main": {tag: {"numbers": keep}}}


def currencies(tag, codes):
    src = fetch("cldr-numbers-full", f"main/{tag}/currencies.json")
    c = src["main"][tag]["numbers"]["currencies"]
    keep = {}
    for code in codes:
        if code not in c:
            continue
        named = code in NAMED_CURRENCIES
        keep[code] = {k: v for k, v in c[code].items()
                      if k == "symbol" or (named and (k == "displayName" or k.startswith("displayName-count-")))}
    return {"main": {tag: {"numbers": {"currencies": keep}}}}


def gregorian(tag):
    src = fetch("cldr-dates-full", f"main/{tag}/ca-gregorian.json")
    g = src["main"][tag]["dates"]["calendars"]["gregorian"]
    keep = {
        "months": {"format": pick(g["months"]["format"], ["wide", "abbreviated"]),
                   "stand-alone": pick(g["months"]["stand-alone"], ["wide", "abbreviated"])},
        "days": {"format": pick(g["days"]["format"], ["wide", "abbreviated"]),
                 "stand-alone": pick(g["days"]["stand-alone"], ["wide", "abbreviated"])},
        "eras": {k: pick(g["eras"][k], ["0", "1"]) for k in ("eraNames", "eraAbbr")},
        "dayPeriods": {"format": {"abbreviated": g["dayPeriods"]["format"]["abbreviated"]}},
        "dateFormats": pick(g["dateFormats"], ["full", "long", "medium", "short"]),
        "timeFormats": pick(g["timeFormats"], ["full", "long", "medium", "short"]),
        "dateTimeFormats": pick(g["dateTimeFormats"], ["full", "long", "medium", "short"]),
    }
    return {"main": {tag: {"dates": {"calendars": {"gregorian": keep}}}}}


def main():
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)
    languages = sorted({t.split("-")[0] for t in LOCALES})

    plurals = fetch("cldr-core", "supplemental/plurals.json")["supplemental"]
    cardinal = plurals["plurals-type-cardinal"]
    write("supplemental/plurals.json", {"supplemental": {
        "version": plurals["version"],
        "plurals-type-cardinal": {k: v for k, v in cardinal.items() if k.split("-")[0] in languages}}})

    data = fetch("cldr-core", "supplemental/currencyData.json")["supplemental"]["currencyData"]
    # The currencies in use somewhere today: a region's tender with no end date.
    codes = set()
    for entries in data["region"].values():
        for entry in entries:
            for code, info in entry.items():
                if "_to" not in info and info.get("_tender", "true") != "false":
                    codes.add(code)
    codes = sorted(codes)
    write("supplemental/currencyData.json", {"supplemental": {"currencyData": {
        "fractions": {k: v for k, v in data["fractions"].items() if k in codes or k == "DEFAULT"}}}})

    periods = fetch("cldr-core", "supplemental/dayPeriods.json")["supplemental"]["dayPeriodRuleSet"]
    write("supplemental/dayPeriods.json", {"supplemental": {"dayPeriodRuleSet": {
        k: v for k, v in periods.items() if k.split("-")[0].split("_")[0] in languages}}})

    likely = fetch("cldr-core", "supplemental/likelySubtags.json")["supplemental"]["likelySubtags"]
    keep = {k: v for k, v in likely.items() if k.split("-")[0] in languages}
    write("supplemental/likelySubtags.json", {"supplemental": {"likelySubtags": keep}})

    parents = fetch("cldr-core", "supplemental/parentLocales.json")["supplemental"]["parentLocales"]["parentLocale"]
    keep = {k: v for k, v in parents.items() if k.split("-")[0] in languages}
    write("supplemental/parentLocales.json", {"supplemental": {"parentLocales": {"parentLocale": keep}}})

    for tag in LOCALES:
        print(f"  {tag}", file=sys.stderr)
        write(f"main/{tag}/numbers.json", numbers(tag))
        write(f"main/{tag}/currencies.json", currencies(tag, codes))
        write(f"main/{tag}/ca-gregorian.json", gregorian(tag))

    with open(os.path.join(OUT, "README.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f"# CLDR {CLDR_VERSION}, reduced\n\n"
                "Generated by `toolchain/tools/kqcldr/fetch_cldr.py` from the official CLDR JSON\n"
                "release (unicode-org/cldr-json); do not edit. koloq-cldr compiles it into\n"
                "`../resources/cldr.ncdat`. Unicode License v3: https://www.unicode.org/license.txt\n")
    print(f"CLDR {CLDR_VERSION}: {len(LOCALES)} locales, {len(codes)} currencies -> {OUT}", file=sys.stderr)


if __name__ == "__main__":
    main()

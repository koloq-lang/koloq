# 6. Read the catalog

The catalog is written in the program. A shop changes its products more often than its
code: you move the catalog to a JSON file that ships with the package, and you read it
with the standard library.

## A file that ships with the package

A package's **resources** are the files it needs that are not code. They live in
`resources/`, next to `src/`, and `koloq` copies them beside the program it builds. Create
`resources/catalog.json`:

```json from=shop/06/resources/catalog.json
{
    "products": [
        { "code": "lamp", "name": "Desk lamp", "price": 4500 },
        { "code": "bulb", "name": "LED bulb", "price": 625, "percent_off": 20 },
        { "code": "chair", "name": "Office chair", "price": 12900 },
        { "code": "mat", "name": "Chair mat", "price": 3450, "percent_off": 10 },
        { "code": "cable", "name": "Extension cable", "price": 990 }
    ]
}
```

Prices stay in cents; a product on sale has a `percent_off`.

## Find what the standard library offers

The standard library is a set of modules you `import`: `io`, `fs`, `text`,
`encoding.json`, `net.http`, `time`… Its reference is published with the toolchain's
documentation, a page per module and per function, with the same layout as the one
`koloq doc` wrote for `shop` in step 5. `koloq-repl` gives the same documentation without
leaving the terminal:

```text
> :doc encoding.json.parse
fn parse(text : string) -> JsonValue
Parses JSON text into a `JsonValue` tree.
> :doc resources.read_text
fn read_text(package : string, rel : string) -> string
The text of the resource `rel` of `package`, decoded as UTF-8.
```

`encoding.json.parse` turns JSON text into a tree of `JsonValue` nodes. A node is read by
key, `doc["products"]`, or by index, and converted with `as_string()`, `as_int()`…;
`has(key)` says whether an object holds a key. An array node can be walked with `for`.

## Load the catalog

`shop.catalog` gets a function that builds a catalog from the JSON text:

```koloq from=shop/06/src/catalog/catalog.kq#load
/#
Reads a catalog from its JSON text: an object whose `products` array holds, for each
product, its `code`, `name` and `price` in cents, and a `percent_off` when it is on sale.
@param json_text  The JSON text.
@returns          The catalog.
@throws encoding.json.JsonException  When the text is not JSON, or a product lacks a field.
#/
export fn load(json_text : string) -> Catalog {
    var catalog = Catalog()
    val doc = encoding.json.parse(json_text)
    for var item in doc["products"] {
        val name = item["name"].as_string()
        val price = item["price"].as_int()
        if item.has("percent_off") {
            catalog.put(item["code"].as_string(), SaleProduct(name, price, item["percent_off"].as_int()))
        } else {
            catalog.put(item["code"].as_string(), Product(name, price))
        }
    }
    return catalog
}
```

The module now imports `encoding.json`. A product without `name`, or a price that is not a
number, throws a `JsonException` with what is wrong: `load` does not guess.

The catalog also gives its codes in order, to list them:

```koloq from=shop/06/src/catalog/catalog.kq#codes
/# The codes of the products, in alphabetical order. #/
fn codes() -> array<string> {
    var codes = self.products.keys()
    codes.sort()
    return codes
}
```

`keys()` gives a map's keys; `sort()` sorts an array in place.

## List it

The program reads the resource with the `resources` module, which finds it beside the
program wherever the program runs, then prints the catalog as a table:

```koloq from=shop/06/src/main.kq#listing
// The catalog as a table: one product a line, the codes and prices aligned.
fn listing(catalog : cat.Catalog) -> string {
    var out = text.StringBuilder()
    for var code in catalog.codes() {
        val product = catalog.find(code)
        out.append("{code:<6} {product.name:<16} {shop.money(product.unit_price()):>8}\n")
    }
    return out.to_string()
}
```

`text.StringBuilder` assembles a long string piece by piece. In the format specifiers,
`<6` aligns a value on the left in six characters, `>8` on the right in eight. The whole
file is [`shop/06/src/main.kq`](shop/06/src/main.kq). After the listing, `main` takes an order at
the till, as in step 4.

```koloq from=shop/06/src/main.kq#load
val catalog = cat.load(resources.read_text("shop", "catalog.json"))
io.print(listing(catalog))
```

```sh
koloq run
```

```text from=shop/06/run.out
bulb   LED bulb             5.00
cable  Extension cable      9.90
chair  Office chair       129.00
lamp   Desk lamp           45.00
mat    Chair mat           31.05
order 1: 3 lines, 97.26, PAID
till closed: 97.26 taken
```

## What you learned

- A package's resources go in `resources/`; `resources.read_text` reads them.
- `encoding.json.parse` reads JSON into a tree; `[key]`, `as_int()`, `has()` read it.
- The standard library's reference documents every module; `:doc` in `koloq-repl` shows one
  function.
- `text.StringBuilder` builds text; `<` and `>` align a value in its width.

**Read next**: [`encoding.json`](../guide/65-encoding.json.md), [`text`](../guide/58-text.md),
[`fs`](../guide/69-fs.md), [`resources`](../guide/126-resources.md),
[Format specifiers](../guide/appendix-d-format-specifiers.md).
Next step: [7. Reports](07-reports.md).

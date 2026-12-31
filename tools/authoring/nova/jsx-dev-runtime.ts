// Capture the placement site, including sites in a loop.
export type Site = { fileName: string; lineNumber: number; columnNumber: number }
export type Element = { kind: string; props: object; site?: Site }

export namespace JSX {
    export type Element = import("./jsx-dev-runtime").Element
    export interface ElementChildrenAttribute { children: unknown }
}

export function jsxDEV<P extends object>(
    tag: (props: P) => Element, props: P, _key: unknown, _static: boolean, site: Site
): Element {
    return { ...tag(props), site }
}

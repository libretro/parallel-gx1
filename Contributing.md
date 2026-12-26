# <a name="main-section-overview"></a>Dolphin Coding Style & Legal Requirements

- [Legal](#legal)
- [Coding style introduction](#introduction)
- [C89 coding style](#c-coding-style)
- [Help](#help)

# <a name="legal"></a>Legal and policies

Summary:

- [Trade secrets](#trade-secrets)
- [Generative AI](#genai)
- [Code licensing](#code-licensing)

## <a name="trade-secrets"></a>Trade secrets

Following all relevant laws is of utmost importance for an emulation project like Dolphin.

If you know any confidential information related to the GameCube, Wii, or Triforce, either because you signed a non-disclosure agreement or because you looked at leaked materials, we ask that you don't contribute code to Dolphin **at all**. While accepting code from contributors who know confidential information is legal if the code is unrelated to the confidential information, we refuse to accept code from such contributors because it greatly increases our review burden and increases the legal risk we take.

Also, this probably goes without saying, but piracy is strictly forbidden both on GitHub and in all other Dolphin channels.

## <a name="genai"></a>Generative AI

We accept contributions from humans, not from AI agents. We expect you to understand and take responsibility for code submitted in your name. If a non-trivial part of your contribution is generated using AI, you need to disclose which parts are generated.

Because large language models are trained on massive amounts of data gathered from the internet, we have to assume that they contain leaked Nintendo information. Therefore, you're not allowed to use LLMs to make changes related to the behavior of the emulated console or to use LLMs to obtain information related to the console.

## <a name="code-licensing"></a>Code licensing

If you make any contributions to Dolphin after December 1st, 2014, you are agreeing that any code you have contributed will be licensed under the GNU GPL version 2 (or any later version).

# <a name="introduction"></a>Coding style introduction

Summary:

- [Aims](#intro-aims)
- [Checking and fixing formatting issues](#intro-formatting-issues)

## <a name="intro-aims"></a>Aims

This guide is for developers who wish to contribute to the Dolphin codebase. It details how to properly style and format code for this project. This guide also offers suggestions on specific functions and other elements that may be used in code.

Following this guide and formatting your code as detailed will likely get your pull request merged much faster than if you don't (assuming the code itself has no mistakes).

The code is C89 that MSVC compiles. `AGENTS.md` has the rules for it, for threads and memory, and the
checks each part of the core has.

## <a name="intro-formatting-issues"></a>Checking and fixing formatting issues

`Source/.clang-format` has the style for new code. clang-format does not line up assignments and
struct members as the core does, so format the lines a change touches, not whole files:

```
git clang-format
```

# <a name="c-coding-style"></a>C89 coding style

- Lines have at most 100 characters.
- Three spaces indent a level, six a continued line. There are no tabs outside makefiles.
- An opening brace goes on a line of its own, except for an initializer's.
- The body of a condition or a loop goes on the next line. One of a single statement needs no braces.
- The asterisk is against the name: `int *var`; a cast has no space: `(int*)var`.
- Comments are `/* */`. They say what the code is for where it does not say so itself.
- Functions, variables and struct members are `lower_case`, with the unit they belong to in front:
  `mtl_state_flush()`. Constants and macros are `UPPER_CASE`. Globals begin with `g_`, a file's own
  with `s_`.
- What only one file uses is `static`.
- Consecutive assignments, and the members of a struct, are lined up.
- A header has a guard of its own name, and includes what it needs itself.
- Includes go at the top: the file's own header, the standard library's, the system's, then the rest,
  relative to `Source/Core`.
- A pointer's target that is not changed is `const`.
- Compiler warnings are fixed.

# <a name="help"></a>Help
If you have any questions about Dolphin's development or would like some help, Dolphin developers use `#dolphin-emu @ irc.libera.chat` to communicate. If you are new to IRC, [Libera.Chat has resources to get started chatting with IRC.](https://libera.chat/)


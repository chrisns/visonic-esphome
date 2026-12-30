---
title: Credits
nav: Credits
order: 11
description: Credits and trademark notice for visonic-esphome.
---

## Credits

This firmware would not exist without **davesmeghead**, whose work it is ported from:

- **[pyvisonic](https://github.com/davesmeghead/pyvisonic)**. The PowerLink master and the panel decoder are a C++ port of pyvisonic 4.1.6. A pinned copy is in `third_party/pyvisonic-4.1.6`.
- **[visonic](https://github.com/davesmeghead/visonic)**, the Home Assistant integration. The English event texts come from it, word for word. Its [wiki](https://github.com/davesmeghead/visonic/wiki) has the wiring photos and pinouts.

Files derived from either project say so in their header.

Thanks too to everyone who has documented the Visonic protocol in issues and forums over the years, and to the ESPHome and Home Assistant projects.

Apple Home uses [Monocypher](https://monocypher.org) by Loup Vaillant.

## Trademarks

Visonic, PowerMaster, PowerMax, PowerLink and PowerManage are trademarks of their owners (Visonic Ltd, part of Johnson Controls). This project is not affiliated with, endorsed by or supported by Visonic, Tyco or Johnson Controls. The names only describe what the firmware works with.

## Not a certified product

This is unofficial alarm firmware. It is not certified, it does not replace professional monitoring, and it may change how your alarm reports events. Test your alarm after installing it.

## Contributing

Issues and pull requests are welcome on [GitHub](https://github.com/chrisns/visonic-esphome). Please:

- run `make test`, and `make ha6` for Home Assistant changes, before you open a pull request;
- never put a real panel id, code, capture, IP address or live log in a commit, an issue or a test fixture. Fixtures use the fake panel id `1A2B3C`, and the pre-commit leak check enforces it;
- report security problems privately (see [Safety and security](security.md#reporting-a-vulnerability)).

Design and engineering notes are in [`docs/design/`](https://github.com/chrisns/visonic-esphome/tree/main/docs/design), starting with `INDEX.md`.

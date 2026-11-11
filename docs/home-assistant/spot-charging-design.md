# Plán řízení spotového nabíjení do 6:00

Jde o návrh navazující části, nikoli nasazený plánovač. První realizovaná část
je [explicitní refresh HA → GW](commands.md). Pro samotný plánovač je vhodný
Node-RED s [JavaScript Function node](https://nodered.org/docs/user-guide/writing-functions):
práce s polem cen a asynchronními výsledky je přehledná.
Stejný postup lze napsat v automatizacích a šablonách HA.

## Plánovač

Vstupy: platné SOC a jeho stáří, cílové SOC, využitelná kapacita baterie,
skutečný nabíjecí výkon/odhad účinnosti, dostupné ceny, povolení algoritmu,
připojený kabel a cílový čas 6:00 v Europe/Prague. Změna cíle, cen, výkonu,
SOC nebo dostupného času přepočítá budoucí plán.

```text
potřebná energie = kapacita × max(0, cílové_SOC − SOC) / 100
potřebný čas = potřebná energie / (výkon ze sítě × účinnost) + časová rezerva
```

Pro plné hodinové bloky lze zaokrouhlit čas nahoru a vybrat X nejlevnějších
hodin. U nynější rozběhnuté hodiny se počítá jen zbývající část, stejně jako
u případného kratšího posledního bloku. Časové bloky mají skutečný začátek a
konec; samotné číslo hodiny není při změně letního/zimního času jednoznačné.
Pokud zdroj cen dodává kratší intervaly, hodinový plán potřebuje jejich
odpovídající průměr při předpokládaném konstantním výkonu v hodině.

Deadlinem je nejbližší budoucí 6:00. Když nejsou ještě dostupné ceny pro celý
zbývající interval, plán se průběžně doplní podle předem zvolené náhradní
strategie. Pokud zbývá právě potřebný čas plus rezerva, přednost dostane
dokončení před cenou: charger se povolí i mimo původně vybrané levné bloky.
Fyzicky nedostatečný výkon, nepřipojené auto nebo porucha musí vyvolat zprávu
o nesplnitelném cíli; software nemůže garantovat plné nabití za těchto podmínek.

## Vykonavatel plánu

1. Aktivní a vybraný blok: povolit AC charger a ověřit přijetí nastavení.
2. Pokud skutečné nabíjení neběží, poslat nový `vehicle.refresh` a zpracovat
   přijetí i výsledek. Současně držet nejvýše jeden refresh v letu.
3. Pořád nenabíjí: další zamýšlený pokus po 5 minutách dostane nové ID.
   Duplikát transportu téhož pokusu používá původní ID a nic znovu neprovádí.
4. Mimo vybraný blok: vypnout AC charger a ověřit skutečný konec nabíjení.
   Pokud se nevypnul, požadavek podle rozhraní chargeru opakovat po 2 minutách.
5. Dosažené cílové SOC: ukončit nabíjení. Při ručním vypnutí algoritmu zrušit
   jeho čekající retry/plán; přesné chování chargeru při vypnutí se nastaví
   podle uživatelovy preference, ne skrytým přepínačem.

Stav povolení chargeru není totéž jako výkon tekoucí do auta. Počítá se také s
rozběhem nabíjení, rezervou a změnou výkonu u vysokého SOC. Pokud budou dostupné
měřené hodnoty, časový odhad se má kalibrovat podle skutečně dodané energie.

Pro realizaci další části bude potřeba určit entity cen (včetně zítřka),
ovládání a výkonu/stavu AC chargeru, cílové SOC a parametr kapacity/rychlosti.
V této změně se cenový plánovač ani žádný automatický pětiminutový retry
neaktivují.
